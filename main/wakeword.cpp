#include "wakeword.h"

#include <new>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/schema/schema_generated.h"

namespace {
static const char *TAG = "HEY_MAX_KWS";
constexpr size_t kFeatureCount = 49U * 10U;
constexpr size_t kTensorArenaBytes = 128U * 1024U;

extern const uint8_t model_start[] asm("_binary_wakeword_model_int8_tflite_start");

static uint8_t *tensor_arena = nullptr;
static tflite::MicroInterpreter *interpreter = nullptr;
static TfLiteTensor *input_tensor = nullptr;
static TfLiteTensor *output_tensor = nullptr;
static tflite::MicroMutableOpResolver<9> resolver;

static bool add_model_ops()
{
    /* Exact builtin operator codes parsed from this trained FlatBuffer:
       AVERAGE_POOL_2D, CONV_2D, DEPTHWISE_CONV_2D, SHAPE,
       STRIDED_SLICE, PACK, RESHAPE, FULLY_CONNECTED, SOFTMAX. */
    return resolver.AddAveragePool2D() == kTfLiteOk &&
           resolver.AddConv2D() == kTfLiteOk &&
           resolver.AddDepthwiseConv2D() == kTfLiteOk &&
           resolver.AddShape() == kTfLiteOk &&
           resolver.AddStridedSlice() == kTfLiteOk &&
           resolver.AddPack() == kTfLiteOk &&
           resolver.AddReshape() == kTfLiteOk &&
           resolver.AddFullyConnected() == kTfLiteOk &&
           resolver.AddSoftmax() == kTfLiteOk;
}
} // namespace

extern "C" bool heymax_wakeword_init(void)
{
    if (interpreter) return true;

    const tflite::Model *model = tflite::GetModel(model_start);
    if (!model || model->version() != TFLITE_SCHEMA_VERSION) {
        ESP_LOGE(TAG, "Wake-word model schema mismatch");
        return false;
    }

    if (!add_model_ops()) {
        ESP_LOGE(TAG, "Could not register the trained model operators");
        return false;
    }

    tensor_arena = static_cast<uint8_t *>(
        heap_caps_malloc(kTensorArenaBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!tensor_arena) {
        tensor_arena = static_cast<uint8_t *>(
            heap_caps_malloc(kTensorArenaBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    }
    if (!tensor_arena) {
        ESP_LOGE(TAG, "Could not allocate %u-byte TFLM tensor arena",
                 static_cast<unsigned>(kTensorArenaBytes));
        return false;
    }

    static tflite::MicroInterpreter static_interpreter(
        model, resolver, tensor_arena, kTensorArenaBytes);
    interpreter = &static_interpreter;

    if (interpreter->AllocateTensors() != kTfLiteOk) {
        ESP_LOGE(TAG, "TFLM AllocateTensors failed; model arena may need adjustment");
        interpreter = nullptr;
        heap_caps_free(tensor_arena);
        tensor_arena = nullptr;
        return false;
    }

    input_tensor = interpreter->input(0);
    output_tensor = interpreter->output(0);
    if (!input_tensor || !output_tensor ||
        input_tensor->type != kTfLiteInt8 ||
        input_tensor->dims->size != 4 ||
        input_tensor->dims->data[0] != 1 ||
        input_tensor->dims->data[1] != 49 ||
        input_tensor->dims->data[2] != 10 ||
        input_tensor->dims->data[3] != 1 ||
        output_tensor->type != kTfLiteInt8 ||
        output_tensor->bytes < 2 ||
        input_tensor->params.scale <= 0.0f ||
        output_tensor->params.scale <= 0.0f) {
        ESP_LOGE(TAG, "Unexpected wake-word model tensor shape/type/quantization");
        interpreter = nullptr;
        heap_caps_free(tensor_arena);
        tensor_arena = nullptr;
        input_tensor = nullptr;
        output_tensor = nullptr;
        return false;
    }

    ESP_LOGI(TAG,
             "Hey Max model loaded: input=[1,49,10,1], INT8 scale=%.8f zp=%d; "
             "output scale=%.8f zp=%d; arena=%u bytes",
             input_tensor->params.scale, input_tensor->params.zero_point,
             output_tensor->params.scale, output_tensor->params.zero_point,
             static_cast<unsigned>(kTensorArenaBytes));
    return true;
}

extern "C" bool heymax_wakeword_score(const int8_t *features,
                                       size_t feature_count,
                                       float *positive_score)
{
    if (!interpreter || !input_tensor || !output_tensor ||
        !features || !positive_score || feature_count != kFeatureCount) {
        return false;
    }

    for (size_t i = 0; i < kFeatureCount; ++i) {
        input_tensor->data.int8[i] = features[i];
    }

    if (interpreter->Invoke() != kTfLiteOk) {
        ESP_LOGE(TAG, "Wake-word inference failed");
        return false;
    }

    /* Class 1 is the positive 'hey max' class, as recorded in metadata.json. */
    const int32_t quantized = output_tensor->data.int8[1];
    *positive_score =
        (static_cast<float>(quantized) - output_tensor->params.zero_point) *
        output_tensor->params.scale;
    return true;
}

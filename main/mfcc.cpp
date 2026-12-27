#include "mfcc.h"

#include <math.h>
#include <string.h>
#include "esp_log.h"

namespace {
constexpr size_t kSamples = 44100;
constexpr size_t kFrameLength = 1024;
constexpr size_t kFrameStep = 882;
constexpr size_t kFrames = 49;
constexpr size_t kFftBins = 513;
constexpr size_t kMels = 40;
constexpr size_t kCoeffs = 10;
constexpr float kPi = 3.14159265358979323846f;
constexpr float kNormTarget = 0.9f;
constexpr float kNormFloor = 1.0e-3f;
constexpr float kLogEpsilon = 1.0e-6f;
constexpr float kMelLow = 20.0f;
constexpr float kMelHigh = 8000.0f;
static const char *TAG = "HEY_MAX_MFCC";
static float g_mel_weights[kFftBins][kMels];
static float g_mfcc[kFrames][kCoeffs];
static Complex g_spectrum[kFrameLength];

struct Complex { float r; float i; };

static void fft1024(Complex *x)
{
    for (size_t i = 1, j = 0; i < kFrameLength; ++i) {
        size_t bit = kFrameLength >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) { Complex t=x[i]; x[i]=x[j]; x[j]=t; }
    }
    for (size_t len = 2; len <= kFrameLength; len <<= 1) {
        const float angle = -2.0f * kPi / static_cast<float>(len);
        const float wr0 = cosf(angle), wi0 = sinf(angle);
        for (size_t base = 0; base < kFrameLength; base += len) {
            float wr = 1.0f, wi = 0.0f;
            for (size_t j = 0; j < len / 2; ++j) {
                const Complex u=x[base+j], v=x[base+j+len/2];
                const float vr=v.r*wr-v.i*wi, vi=v.r*wi+v.i*wr;
                x[base+j] = {u.r+vr,u.i+vi};
                x[base+j+len/2] = {u.r-vr,u.i-vi};
                const float next_wr=wr*wr0-wi*wi0;
                wi=wr*wi0+wi*wr0; wr=next_wr;
            }
        }
    }
}

static float hz_to_mel(float hz)
{
    return 1127.0f * logf(1.0f + hz / 700.0f);
}

static void make_mel_weights(float weights[kFftBins][kMels])
{
    const float low=hz_to_mel(kMelLow), high=hz_to_mel(kMelHigh);
    float edges[kMels+2];
    for (size_t i=0;i<kMels+2;++i)
        edges[i]=low+(high-low)*static_cast<float>(i)/static_cast<float>(kMels+1);
    for (size_t b=0;b<kFftBins;++b) {
        const float hz=static_cast<float>(b)*44100.0f/1024.0f;
        const float mel=hz_to_mel(hz);
        for (size_t m=0;m<kMels;++m) {
            const float lower=(mel-edges[m])/(edges[m+1]-edges[m]);
            const float upper=(edges[m+2]-mel)/(edges[m+2]-edges[m+1]);
            const float w=fminf(lower,upper);
            weights[b][m]=fmaxf(0.0f,w);
        }
    }
}
} // namespace

extern "C" bool heymax_mfcc_quantize(const int16_t *pcm, size_t sample_count,
                                      float input_scale, int32_t input_zero_point,
                                      int8_t *features, size_t feature_count)
{
    if (!pcm || !features || sample_count != kSamples ||
        feature_count != kFrames*kCoeffs || input_scale <= 0.0f) return false;

    int32_t peak=0;
    for(size_t i=0;i<kSamples;++i) {
        const int32_t v=pcm[i];
        const int32_t a=(v<0)?-v:v;
        if(a>peak) peak=a;
    }
    const float peak_f=static_cast<float>(peak)/32768.0f;
    const float gain=kNormTarget/fmaxf(peak_f,kNormFloor);

    make_mel_weights(g_mel_weights);

    for(size_t frame=0;frame<kFrames;++frame) {
        const size_t start=frame*kFrameStep;
        for(size_t n=0;n<kFrameLength;++n) {
            const float hann=0.5f-0.5f*cosf(2.0f*kPi*static_cast<float>(n)/kFrameLength);
            const float sample=(static_cast<float>(pcm[start+n])/32768.0f)*gain;
            g_spectrum[n]={sample*hann,0.0f};
        }
        fft1024(g_spectrum);
        float log_mel[kMels];
        for(size_t m=0;m<kMels;++m) {
            float energy=0.0f;
            for(size_t b=0;b<kFftBins;++b) {
                const float power=g_spectrum[b].r*spectrum[b].r+g_spectrum[b].i*spectrum[b].i;
                energy+=power*g_mel_weights[b][m];
            }
            log_mel[m]=logf(energy+kLogEpsilon);
        }
        for(size_t c=0;c<kCoeffs;++c) {
            float sum=0.0f;
            for(size_t m=0;m<kMels;++m)
                sum+=log_mel[m]*cosf(kPi*static_cast<float>(c)*(2.0f*m+1.0f)/(2.0f*kMels));
            g_mfcc[frame][c]=2.0f*sum;
        }
    }

    float mean=0.0f;
    for(size_t f=0;f<kFrames;++f)
        for(size_t c=0;c<kCoeffs;++c) mean+=g_mfcc[f][c];
    mean/=static_cast<float>(kFrames*kCoeffs);
    float variance=0.0f;
    for(size_t f=0;f<kFrames;++f)
        for(size_t c=0;c<kCoeffs;++c) {
            const float d=g_mfcc[f][c]-mean;
            variance+=d*d;
        }
    variance/=static_cast<float>(kFrames*kCoeffs);
    const float stddev=sqrtf(variance)+1.0e-6f;

    size_t out=0;
    for(size_t f=0;f<kFrames;++f) {
        for(size_t c=0;c<kCoeffs;++c) {
            float v=(mfcc[f][c]-mean)/stddev;
            v=fmaxf(-3.0f,fminf(3.0f,v));
            float q=roundf(v/input_scale+static_cast<float>(input_zero_point));
            q=fmaxf(-128.0f,fminf(127.0f,q));
            features[out++]=static_cast<int8_t>(q);
        }
    }
    return true;
}

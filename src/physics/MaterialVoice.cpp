// Material DSP (marathon_spatial/physics/MaterialVoice.hpp): recorded sounds shaped by the physics that caused them.
// Fixed-order double arithmetic, no fast-math (the library's flags), so a voice's bits depend only on its inputs.
#include "marathon_spatial/physics/MaterialVoice.hpp"
#include <Accelerate/Accelerate.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <numbers>
#include <vector>

namespace mspatial::physics {
namespace {
constexpr double Pi=std::numbers::pi;
double clamp01(double v){return std::isfinite(v)?std::clamp(v,0.,1.):0.;}
double finiteOr(double v,double fallback){return std::isfinite(v)?v:fallback;}

// ---- Spectra (vDSP real DFT) --------------------------------------------------------------------------------------------
// Magnitudes of the Hann-windowed buffer, zero-padded to a power of two of at least minimumLength, bins 0..N/2.
struct Spectrum {std::vector<double> magnitude;double binHz{};};
Spectrum spectrumOf(std::span<const float> x,double fs,std::size_t minimumLength){
    Spectrum s;if(x.empty()||!(fs>0))return s;
    std::size_t n=std::max<std::size_t>(minimumLength,16);while(n<x.size())n<<=1;
    std::vector<float> even(n/2,0.f),odd(n/2,0.f);
    const double m=double(x.size());
    for(std::size_t i=0;i<x.size();++i){
        const double w=x.size()>1?.5-.5*std::cos(2*Pi*double(i)/(m-1)):1.;
        const float v=float(double(x[i])*w);
        if(i&1)odd[i/2]=v;else even[i/2]=v;
    }
    // vDSP_DFT_zrop_CreateSetup: real forward DFT of n real values, input as even/odd split, output packed (DC real in Or[0],
    // Nyquist in Oi[0]), scaled by 2.
    vDSP_DFT_Setup setup=vDSP_DFT_zrop_CreateSetup(nullptr,vDSP_Length(n),vDSP_DFT_FORWARD);
    if(!setup)return s;
    vDSP_DFT_Execute(setup,even.data(),odd.data(),even.data(),odd.data());
    vDSP_DFT_DestroySetup(setup);
    s.magnitude.resize(n/2+1);s.binHz=fs/double(n);
    s.magnitude[0]=std::fabs(double(even[0]));s.magnitude[n/2]=std::fabs(double(odd[0]));
    for(std::size_t k=1;k<n/2;++k)s.magnitude[k]=std::hypot(double(even[k]),double(odd[k]));
    return s;
}
double median(std::vector<double> v){
    if(v.empty())return 0;const auto mid=v.begin()+std::ptrdiff_t(v.size()/2);std::nth_element(v.begin(),mid,v.end());return *mid;}
// |DTFT| of a pre-windowed buffer at f (Hz). Direct sum with a double phasor, renormalised every 1024 steps.
double dtftMagnitude(const std::vector<double>& w,double fs,double f){
    const double theta=2*Pi*f/fs;const double c=std::cos(theta),s=-std::sin(theta);
    double pr=1,pi=0,re=0,im=0;
    for(std::size_t i=0;i<w.size();++i){
        re+=w[i]*pr;im+=w[i]*pi;
        const double nr=pr*c-pi*s,ni=pr*s+pi*c;pr=nr;pi=ni;
        if((i&1023)==1023){const double a=double(i+1)*theta;pr=std::cos(a);pi=-std::sin(a);}
    }
    return std::hypot(re,im);
}
std::vector<double> hannWindowed(std::span<const float> x){
    std::vector<double> w(x.size());const double m=double(x.size());
    for(std::size_t i=0;i<x.size();++i)w[i]=double(x[i])*(x.size()>1?.5-.5*std::cos(2*Pi*double(i)/(m-1)):1.);
    return w;
}

// ---- Band-limited interpolation -----------------------------------------------------------------------------------------
// J. O. Smith and P. Gossett, "A flexible sampling-rate conversion method", Proc. IEEE ICASSP 1984; J. O. Smith, "Digital Audio
// Resampling Home Page" (CCRMA): a Kaiser-windowed sinc table of Zeros zero crossings, Resolution entries per crossing, linearly
// interpolated, with the kernel stretched by 1/rate when reading faster than the source (anti-aliasing).
constexpr int Zeros=16,Resolution=512;
constexpr double KaiserBeta=8; // about 80 dB stopband for this length (Kaiser's formula A = beta/0.1102 + 8.7)
double besselI0(double x){double sum=1,term=1;for(int k=1;k<40;++k){term*=(x/(2*k))*(x/(2*k));sum+=term;if(term<1e-17*sum)break;}return sum;}
struct SincTable {
    std::array<float,Zeros*Resolution+1> value{};std::array<float,Zeros*Resolution+1> delta{};
    SincTable(){
        const double norm=besselI0(KaiserBeta);
        for(int l=0;l<=Zeros*Resolution;++l){
            const double t=double(l)/Resolution,u=double(l)/(Zeros*Resolution);
            const double sinc=l==0?1.:std::sin(Pi*t)/(Pi*t);
            value[std::size_t(l)]=float(sinc*besselI0(KaiserBeta*std::sqrt(std::max(0.,1-u*u)))/norm);
        }
        for(int l=0;l<Zeros*Resolution;++l)delta[std::size_t(l)]=value[std::size_t(l)+1]-value[std::size_t(l)];
        delta[Zeros*Resolution]=0;
    }
};
const SincTable& sincTable(){static const SincTable table;return table;}
// The source at a fractional position, filtered to cutoff (fraction of the source Nyquist, <= 1).
double interpolate(const SincTable& t,const float* x,std::int64_t n,double position,double cutoff){
    const double base=std::floor(position);const std::int64_t i=std::int64_t(base);const double f=position-base;
    const double step=cutoff*Resolution;constexpr double End=double(Zeros*Resolution);
    double acc=0;
    double u=f*step;
    for(std::int64_t k=0;u<End;++k,u+=step){
        const std::int64_t j=i-k;if(j<0)break;
        const int idx=int(u);const double fr=u-double(idx);
        if(j<n)acc+=double(x[j])*(double(t.value[std::size_t(idx)])+fr*double(t.delta[std::size_t(idx)]));
    }
    u=(1-f)*step;
    for(std::int64_t k=0;u<End;++k,u+=step){
        const std::int64_t j=i+1+k;if(j>=n)break;
        const int idx=int(u);const double fr=u-double(idx);
        if(j>=0)acc+=double(x[j])*(double(t.value[std::size_t(idx)])+fr*double(t.delta[std::size_t(idx)]));
    }
    return cutoff*acc;
}

// ---- Biquads (R. Bristow-Johnson, "Cookbook formulae for audio EQ biquad filter coefficients") -------------------------
struct Biquad {
    double b0{1},b1{},b2{},a1{},a2{},x1{},x2{},y1{},y2{};
    double operator()(double x){const double y=b0*x+b1*x1+b2*x2-a1*y1-a2*y2;x2=x1;x1=x;y2=y1;y1=y;return y;}
    void set(double B0,double B1,double B2,double A0,double A1,double A2){b0=B0/A0;b1=B1/A0;b2=B2/A0;a1=A1/A0;a2=A2/A0;}
    void highShelf(double fs,double f0,double dB){ // shelf slope S = 1
        const double A=std::pow(10.,dB/40),w=2*Pi*std::min(f0,.45*fs)/fs,c=std::cos(w),alpha=std::sin(w)/2*std::sqrt(2.),sa=2*std::sqrt(A)*alpha;
        set(A*((A+1)+(A-1)*c+sa),-2*A*((A-1)+(A+1)*c),A*((A+1)+(A-1)*c-sa),(A+1)-(A-1)*c+sa,2*((A-1)-(A+1)*c),(A+1)-(A-1)*c-sa);}
    void lowPass(double fs,double f0){ // Butterworth, Q = 1/sqrt(2)
        const double w=2*Pi*std::min(f0,.45*fs)/fs,c=std::cos(w),alpha=std::sin(w)/std::numbers::sqrt2;
        set((1-c)/2,1-c,(1-c)/2,1+alpha,-2*c,1-alpha);}
};
// Deterministic generator (SplitMix64), uniform doubles in [0, 1).
struct Random {
    std::uint64_t s{1};
    std::uint64_t next(){std::uint64_t z=(s+=0x9e3779b97f4a7c15ull);z=(z^(z>>30))*0xbf58476d1ce4e5b9ull;z=(z^(z>>27))*0x94d049bb133111ebull;return z^(z>>31);}
    double uniform(){return double(next()>>11)*(1./9007199254740992.);}
};
}

// ---- Measurement -------------------------------------------------------------------------------------------------------
double refinePeakHz(std::span<const float> mono,double fs,double guess,double half){
    if(mono.empty()||!(fs>0)||!(guess>0))return 0;
    const auto w=hannWindowed(mono);
    double lo=std::max(1e-3,guess-std::fabs(half)),hi=std::min(.5*fs,guess+std::fabs(half));
    constexpr double G=0.6180339887498949;
    double a=hi-G*(hi-lo),b=lo+G*(hi-lo),fa=dtftMagnitude(w,fs,a),fb=dtftMagnitude(w,fs,b);
    for(int i=0;i<48&&hi-lo>1e-7*guess;++i){
        if(fa>=fb){hi=b;b=a;fb=fa;a=hi-G*(hi-lo);fa=dtftMagnitude(w,fs,a);}
        else{lo=a;a=b;fa=fb;b=lo+G*(hi-lo);fb=dtftMagnitude(w,fs,b);}
    }
    return .5*(lo+hi);
}
PowerSpectrum powerSpectrum(std::span<const float> mono,double fs,std::size_t minimumLength){
    auto s=spectrumOf(mono,fs,minimumLength);PowerSpectrum p;p.binHz=s.binHz;p.power.resize(s.magnitude.size());
    for(std::size_t k=0;k<s.magnitude.size();++k)p.power[k]=s.magnitude[k]*s.magnitude[k];
    return p;
}
double spectralCentroidHz(std::span<const float> mono,double fs){
    const auto s=spectrumOf(mono,fs,4096);double num=0,den=0;
    for(std::size_t k=1;k<s.magnitude.size();++k){const double p=s.magnitude[k]*s.magnitude[k];num+=p*double(k)*s.binHz;den+=p;}
    return den>0?num/den:0;
}
double energyAboveHz(std::span<const float> mono,double fs,double f){
    const auto s=spectrumOf(mono,fs,4096);double above=0,all=0;
    for(std::size_t k=1;k<s.magnitude.size();++k){const double p=s.magnitude[k]*s.magnitude[k];all+=p;if(double(k)*s.binHz>=f)above+=p;}
    return all>0?above/all:0;
}
RecordingAnalysis analyzeRecording(std::span<const float> x,double fs){
    RecordingAnalysis r;if(x.empty()||!(fs>0))return r;
    double peak=0;for(const float v:x)peak=std::max(peak,std::fabs(double(v)));
    if(!(peak>0))return r;
    std::size_t onset=0;while(onset<x.size()&&std::fabs(double(x[onset]))<=.01*peak)++onset;
    r.onsetSeconds=double(onset)/fs;
    // Envelope: RMS of 5 ms frames from the onset.
    const std::size_t frame=std::max<std::size_t>(1,std::size_t(.005*fs));
    std::vector<double> env;
    for(std::size_t i=onset;i+frame<=x.size();i+=frame){double e=0;for(std::size_t j=0;j<frame;++j)e+=double(x[i+j])*x[i+j];env.push_back(std::sqrt(e/double(frame)));}
    if(!env.empty()){
        const auto top=std::size_t(std::max_element(env.begin(),env.end())-env.begin());
        r.attackSeconds=(double(top)+.5)*double(frame)/fs;
        // Log-linear fit from the peak down to 40 dB under it (or the end).
        const double peakDb=20*std::log10(env[top]);
        double st=0,sd=0,stt=0,std_=0,count=0,lowest=peakDb;
        for(std::size_t k=top;k<env.size();++k){
            if(!(env[k]>0))break;const double d=20*std::log10(env[k]);if(d<peakDb-40)break;
            const double t=double(k-top)*double(frame)/fs;st+=t;sd+=d;stt+=t*t;std_+=t*d;++count;lowest=std::min(lowest,d);}
        if(count>=3&&peakDb-lowest>=20){
            const double slope=(count*std_-st*sd)/(count*stt-st*st);
            if(slope<0)r.decay60Seconds=-60/slope;}
    }
    const std::size_t length=std::min<std::size_t>(x.size()-onset,std::size_t(fs));
    const auto window=x.subspan(onset,length);
    if(window.size()<64)return r;
    r.centroidHz=spectralCentroidHz(window,fs);
    // Peaks are picked on a Welch average (Hann segments of 8192 at half overlap, zero-padded to 16384), so the spread of a
    // noise-like recording's bins (about 12 dB of max over median on one 1 s periodogram) cannot pass for a partial; the pick is
    // then refined on the whole window's DTFT.
    const std::size_t segment=std::min<std::size_t>(8192,window.size());
    std::vector<double> power;double binHz=0;std::size_t segments=0;double energySum=0,energySquares=0;
    for(std::size_t at=0;at+segment<=window.size();at+=std::max<std::size_t>(1,segment/2)){
        const auto s=spectrumOf(window.subspan(at,segment),fs,16384);
        if(power.empty())power.assign(s.magnitude.size(),0.);
        double energy=0;for(std::size_t k=0;k<power.size();++k){const double p=s.magnitude[k]*s.magnitude[k];power[k]+=p;energy+=p;}
        energySum+=energy;energySquares+=energy*energy;binHz=s.binHz;++segments;
    }
    if(!segments||power.size()<8||!(energySquares>0))return r;
    // A short sound is averaged over few segments, and noise peaks then stand higher: the prominence is reported less 6 dB over
    // the effective segment count (energy-weighted, (sum E)^2 / sum E^2). Calibrated so decaying white noise stays under the
    // trust threshold (material_dsp_tests); [presentation-free: a statistical guard, not a mapping].
    const double noiseAllowance=6/(energySum*energySum/energySquares);
    const std::size_t lo=std::max<std::size_t>(2,std::size_t(std::ceil(30/binHz))),hi=std::min(power.size()-3,std::size_t(std::min(16000.,.45*fs)/binHz));
    if(lo>=hi)return r;
    double top=0;for(std::size_t k=lo;k<=hi;++k)top=std::max(top,power[k]);
    if(!(top>0))return r;
    // The lowest candidate within 20 dB of the strongest that rings (prominent); with none, the most prominent, reported untrusted.
    double bestProminence=-1e300,bestHz=0;
    for(std::size_t k=lo;k<=hi;++k){
        const double m=power[k];
        if(m<.01*top||m<power[k-1]||m<power[k-2]||m<=power[k+1]||m<=power[k+2])continue;
        // Prominence: over the median of the third-octave band around it, its own main lobe excluded.
        const double f=double(k)*binHz;
        // At least 12 bins each side, so a low peak still has a floor to stand on.
        const std::size_t a=std::max<std::size_t>(1,std::min(std::size_t(f/std::cbrt(2.)/binHz),k>13?k-12:1)),b=std::min(power.size()-1,std::max(std::size_t(f*std::cbrt(2.)/binHz),k+12));
        std::vector<double> band;for(std::size_t j=a;j<=b;++j)if(j+4<k||j>k+4)band.push_back(power[j]);
        const double floor=median(std::move(band));
        const double prominence=floor>0?10*std::log10(m/floor)-noiseAllowance:0;
        if(prominence>=MinimumFundamentalConfidenceDb){bestProminence=prominence;bestHz=f;break;}
        if(prominence>bestProminence){bestProminence=prominence;bestHz=f;}
    }
    if(bestHz>0){
        // Refine: a 0.1-bin grid over +-1.5 bins of the whole window's DTFT, then a golden-section search around the best.
        const auto w=hannWindowed(window);double bestF=bestHz,bestM=-1;
        for(int i=-15;i<=15;++i){const double f=bestHz+.1*i*binHz;if(f<=0)continue;const double m=dtftMagnitude(w,fs,f);if(m>bestM){bestM=m;bestF=f;}}
        r.confidenceDb=bestProminence;r.fundamentalHz=refinePeakHz(window,fs,bestF,.1*binHz);
    }
    return r;
}

// ---- Mapping -----------------------------------------------------------------------------------------------------------
double hertzDurationRatio(double v,double vref) noexcept{
    if(!(v>0)||!(vref>0)||!std::isfinite(v)||!std::isfinite(vref))return 1;
    return std::pow(vref/v,.2);
}
double contactSoundReferenceSpeed(int strength) noexcept{return strength<=0?.35:strength==1?1.:2.8;}
MaterialVoiceParams materialVoiceParams(const MaterialEventState& s){
    MaterialVoiceParams p;p.seed=s.seed?s.seed:1;
    // 1. Size and stiffness: the object's own lowest mode against the recording's fundamental; a line's tension on top.
    double ratio=1;
    if(s.objectLowestModeHz>0&&s.recordingFundamentalHz>0&&s.recordingConfidenceDb>=MinimumFundamentalConfidenceDb)ratio=s.objectLowestModeHz/s.recordingFundamentalHz;
    // Mersenne's laws: a string's frequencies scale as sqrt(T / mu) (M. Mersenne, Harmonie universelle, 1636; any acoustics text).
    const double tension=s.tensionN>0&&s.referenceTensionN>0?std::sqrt(s.tensionN/s.referenceTensionN):1.;
    p.pitchRatio=std::clamp(finiteOr(ratio*tension,1),.25,4.);
    p.tailFrequencyScale=std::clamp(finiteOr(tension,1),.25,4.);
    // 2. Speed and hardness: the half-sine force spectrum falls as (pi / omega tau)^2 above omega tau = pi, so against the recording's
    //    contact the high band moves by (tau_ref / tau)^2, 40 log10(tau_ref / tau) dB, with its corner at 1 / (2 tau_ref).
    if(s.impactSpeedMPerS>0&&s.referenceSpeedMPerS>0){
        const double r=hertzDurationRatio(s.impactSpeedMPerS,s.referenceSpeedMPerS);
        p.tiltDb=std::clamp(40*std::log10(1/r),-12.,12.);
        p.transientGain=std::clamp(1/r,.7,1.6); // [presentation]
        if(s.contactSeconds>0)p.tiltCornerHz=std::clamp(1/(2*s.contactSeconds/r),500.,8000.);
    }
    // 3. The tail is the object's when the host gives its modes; the voice falls back to the recording alone otherwise.
    p.tailMix=1;
    // 4. State. Every factor below is [presentation]: no published value maps these states onto a damping multiple.
    const double d=clamp01(s.damage),l=clamp01(s.looseness),w=clamp01(s.wetness),f=clamp01(s.foam),fill=clamp01(s.fill);
    p.dampingScale=(1+4*d)*(1+2*w)*(1+4*f)*(1+5*fill);
    p.extraDecayPerSecond=20*d+8*w+15*f+10*fill;
    p.rattle=clamp01(.8*d+.4*l);
    if(w>0||f>0){
        double cut=16000*std::pow(2000./16000.,w);
        if(f>0)cut=std::min(cut,16000*std::pow(1000./16000.,f));
        p.highCutHz=cut;
    }
    p.tailGain=1-.8*fill;
    if(s.thermalTicks&&s.temperatureK>s.ambientK+40)p.thermalTicksPerSecond=6*std::min(1.,(s.temperatureK-s.ambientK-40)/400);
    return p;
}
std::size_t materialTailFromModel(const ModalModel& model,std::uint32_t sample,double contactSeconds,std::span<MaterialTailMode> out){
    if(out.empty()||model.modes.empty()||sample>=model.samples.size())return 0;
    const double tau=std::clamp(finiteOr(contactSeconds,1e-3),MinimumContactSeconds,MaximumContactSeconds);
    struct Candidate {double weight;std::size_t mode;double amplitude;};
    std::vector<Candidate> all;all.reserve(model.modes.size());
    for(std::size_t k=0;k<model.modes.size();++k){
        const auto& m=model.modes[k];
        // ModalSynth's output for unit impulse: surfaceRms omega q, with q's amplitude g P / omega_d.
        const double wd=m.angularFrequency*std::sqrt(1-m.dampingRatio*m.dampingRatio);
        const double a=double(model.gain(sample,k))*halfSinePulseSpectrum(m.angularFrequency,tau)/wd*m.surfaceRms*m.angularFrequency;
        if(std::isfinite(a)&&a!=0)all.push_back({std::fabs(a),k,a});
    }
    std::sort(all.begin(),all.end(),[](const Candidate& a,const Candidate& b){return a.weight!=b.weight?a.weight>b.weight:a.mode<b.mode;});
    const std::size_t n=std::min(all.size(),out.size());
    std::sort(all.begin(),all.begin()+std::ptrdiff_t(n),[](const Candidate& a,const Candidate& b){return a.mode<b.mode;});
    for(std::size_t i=0;i<n;++i){const auto& m=model.modes[all[i].mode];out[i]={m.frequencyHz,m.dampingRatio,all[i].amplitude};}
    return n;
}
double lowestExcitedModeHz(const ModalModel& model,std::uint32_t sample,double share){
    if(model.modes.empty()||sample>=model.samples.size())return 0;
    double top=0;for(std::size_t k=0;k<model.modes.size();++k)top=std::max(top,std::fabs(double(model.gain(sample,k))));
    if(!(top>0))return 0;
    for(std::size_t k=0;k<model.modes.size();++k)if(std::fabs(double(model.gain(sample,k)))>=share*top)return model.modes[k].frequencyHz;
    return 0;
}

// ---- MaterialVoice -----------------------------------------------------------------------------------------------------
struct MaterialVoice::Impl {
    struct Mode {double c1{},c2{},q1{},q2{},sinTheta{},amplitude{};};
    MaterialVoiceSettings settings;const SincTable& table{sincTable()};
    std::shared_ptr<const MonoSample> sample;const float* src{};std::int64_t frames{};
    double position{},step{1},cutoff{1};
    MaterialVoiceParams p;
    std::vector<Mode> modes;std::uint32_t modeCount{};
    std::uint64_t n{},attack{},crossfade{1},tickEnd{},nextTick{std::numeric_limits<std::uint64_t>::max()},lastBuzz{};
    Biquad tilt,highCut;bool tiltOn{},highCutOn{};
    double decayMul{1},decay{1},transientMul{1},transient{};
    double envelope{},envelopeMul{},previous{},buzzAmplitude{},dcX{},dcY{},dcR{};
    int buzzLeft{};
    double chunkPeak{};std::uint32_t chunkFrames{};
    bool active{},recordingDone{true},tailOn{};
    Random random;Stats stats;
    explicit Impl(const MaterialVoiceSettings& s):settings(s){
        settings.maximumTailModes=std::min(settings.maximumTailModes,MaterialVoiceSettings::MaximumTailModes);
        if(!(settings.sampleRateHz>0))settings.sampleRateHz=48000;
        modes.resize(settings.maximumTailModes);
    }
    [[nodiscard]] double fs()const{return settings.sampleRateHz;}
    void start(std::shared_ptr<const MonoSample> s,const MaterialVoiceParams& params,std::span<const MaterialTailMode> tail){
        stats={};n=0;active=false;recordingDone=true;tailOn=false;modeCount=0;
        sample=std::move(s);
        if(!sample||sample->frames.empty()||!(sample->sampleRateHz>0))return;
        p=params;src=sample->frames.data();frames=std::int64_t(sample->frames.size());
        p.pitchRatio=std::clamp(finiteOr(p.pitchRatio,1),.25,4.);
        step=p.pitchRatio*sample->sampleRateHz/fs();cutoff=std::min(1.,1/step);position=0;
        random.s=p.seed?p.seed:1;
        attack=std::uint64_t(std::max(0.,finiteOr(p.attackSeconds,.03))*fs());crossfade=std::max<std::uint64_t>(1,std::uint64_t(std::max(0.,finiteOr(p.crossfadeSeconds,.02))*fs()));
        tiltOn=std::fabs(p.tiltDb)>1e-3;tilt={};if(tiltOn)tilt.highShelf(fs(),std::max(20.,p.tiltCornerHz),std::clamp(p.tiltDb,-24.,24.));
        highCutOn=p.highCutHz>0&&p.highCutHz<.45*fs();highCut={};if(highCutOn)highCut.lowPass(fs(),p.highCutHz);
        decay=1;decayMul=std::exp(-std::max(0.,finiteOr(p.extraDecayPerSecond,0))/fs());
        transient=std::max(-1.,finiteOr(p.transientGain,1)-1);transientMul=std::exp(-1/(.004*fs())); // 4 ms lift [presentation]
        envelope=0;envelopeMul=std::exp(-1/(.01*fs()));previous=0;buzzLeft=0;buzzAmplitude=0;lastBuzz=0;dcX=dcY=0;dcR=1-2*Pi*20/fs();
        chunkPeak=0;chunkFrames=0;
        // Tail: the object's modes from the attack's end, level-matched to the recording mid-crossfade.
        const double fScale=std::clamp(finiteOr(p.tailFrequencyScale,1),.25,4.),dScale=std::max(0.,finiteOr(p.dampingScale,1));
        const double tMatch=(double(attack)+.5*double(crossfade))/fs();
        double tailPower=0;
        for(const auto& m:tail){
            if(modeCount>=settings.maximumTailModes)break;
            const double f=m.frequencyHz*fScale,xi=std::min(.9,m.dampingRatio*dScale);
            if(!(f>0)||f>=.45*fs()||!std::isfinite(m.amplitude)||m.amplitude==0)continue;
            const double w=2*Pi*f,wd=w*std::sqrt(1-xi*xi),r=std::exp(-xi*w/fs()),theta=wd/fs();
            auto& q=modes[modeCount++];q.c1=2*r*std::cos(theta);q.c2=r*r;q.sinTheta=std::sin(theta);q.amplitude=m.amplitude;
            tailPower+=.5*m.amplitude*m.amplitude*std::exp(-2*xi*w*tMatch);
        }
        // The recording's RMS over the crossfade, as it plays (source positions at this step, its decay applied).
        double recPower=0;std::uint64_t counted=0;
        for(std::uint64_t k=attack;k<attack+crossfade;++k){
            const auto j=std::int64_t(double(k)*step);if(j>=frames)break;
            const double v=double(src[j])*std::exp(-std::max(0.,finiteOr(p.extraDecayPerSecond,0))*double(k)/fs());recPower+=v*v;++counted;}
        if(counted)recPower/=double(counted);
        if(!(recPower>0)){ // A recording over before the crossfade: its own level, early.
            double e=0;std::int64_t c=0;for(std::int64_t j=0;j<std::min<std::int64_t>(frames,std::int64_t(.02*sample->sampleRateHz));++j){e+=double(src[j])*src[j];++c;}
            recPower=c?.25*e/double(c):0;}
        const double scale=tailPower>0&&recPower>0?std::sqrt(recPower/tailPower)*std::max(0.,finiteOr(p.tailGain,1)):0;
        stats.tailScale=scale;
        if(scale>0&&finiteOr(p.tailMix,0)>0){
            for(std::uint32_t i=0;i<modeCount;++i){ // q(k) = A r^k sin(theta k), started at the attack's end
                auto& q=modes[i];const double r=std::sqrt(q.c2),theta=std::atan2(q.sinTheta,q.c1/(2*r));
                const double a=q.amplitude*scale,k1=double(attack)-1,k2=double(attack)-2;
                q.q1=a*std::pow(r,k1)*std::sin(theta*k1);q.q2=a*std::pow(r,k2)*std::sin(theta*k2);q.amplitude=a;}
            tailOn=modeCount>0;
        }else modeCount=0;
        if(!tailOn)p.tailMix=0;
        p.tailMix=std::clamp(p.tailMix,0.,1.);
        stats.tailModes=modeCount;
        if(tailOn&&p.thermalTicksPerSecond>0){
            tickEnd=std::uint64_t(3*fs());nextTick=attack+std::uint64_t(-std::log(1-random.uniform())*fs()/p.thermalTicksPerSecond);
        }else{tickEnd=0;nextTick=std::numeric_limits<std::uint64_t>::max();}
        active=true;recordingDone=false;
    }
    void render(float* out,std::size_t count){
        if(!active){std::fill(out,out+count,0.f);return;}
        const double gain=finiteOr(p.gain,1);
        for(std::size_t i=0;i<count;++i){
            double w=1;if(p.tailMix>0)w=n<attack?0.:n<attack+crossfade?double(n-attack)/double(crossfade):1.;
            double y=0;
            if(!recordingDone){
                const double gRec=p.tailMix>0?(1-p.tailMix)+p.tailMix*std::cos(.5*Pi*w):1.;
                double x=interpolate(table,src,frames,position,cutoff);
                if(tiltOn)x=tilt(x);
                y+=x*decay*(1+transient)*gRec;
                decay*=decayMul;transient*=transientMul;position+=step;
                if(position>=double(frames)+Zeros/cutoff+1||(p.tailMix>=1&&w>=1))recordingDone=true;
            }
            if(tailOn&&n>=attack){
                if(n==nextTick&&n<tickEnd){ // A thermal tick: a small strike on the same modes [presentation: 5 % of the matched level].
                    const double level=.05*(.3+.7*random.uniform());
                    for(std::uint32_t k=0;k<modeCount;++k)modes[k].q1+=level*modes[k].amplitude*modes[k].sinTheta;
                    ++stats.thermalTicks;
                    nextTick=n+1+std::uint64_t(-std::log(1-random.uniform())*fs()/p.thermalTicksPerSecond);
                }
                double sum=0;
                for(std::uint32_t k=0;k<modeCount;++k){auto& q=modes[k];const double v=q.c1*q.q1-q.c2*q.q2;q.q2=q.q1;q.q1=v;sum+=v;}
                y+=p.tailMix*std::sin(.5*Pi*w)*sum;
            }
            if(p.rattle>0){
                // A crack that claps: its faces carry compression but open in tension (bilinear stiffness), which adds harmonics and
                // intermodulation; each closing strikes the faces together (buzz). I. Solodov, "Ultrasonics of non-linear contacts",
                // Ultrasonics 36 (1998) describes the mechanism; the depths here are [presentation].
                const double clapped=y>=0?y:y*(1-.6*p.rattle);
                envelope=std::max(std::fabs(y),envelope*envelopeMul);
                double buzz=0;
                if(previous<0&&y>=0&&envelope>1e-4&&n-lastBuzz>=std::uint64_t(fs()/150)){buzzLeft=24;buzzAmplitude=.35*p.rattle*envelope;lastBuzz=n;++stats.buzzTicks;}
                if(buzzLeft>0){buzz=buzzAmplitude*(2*random.uniform()-1)*double(buzzLeft)/24.;--buzzLeft;}
                previous=y;
                const double v=clapped+buzz;dcY=v-dcX+dcR*dcY;dcX=v;y=dcY;
            }
            if(highCutOn)y=highCut(y);
            y*=gain;
            out[i]=float(y);
            chunkPeak=std::max(chunkPeak,std::fabs(y));
            if(++chunkFrames==256){
                if(recordingDone&&(!tailOn||chunkPeak<settings.cullLevel*std::max(gain,1e-9))&&n>=tickEnd&&buzzLeft==0){active=false;++n;++stats.framesRendered;std::fill(out+i+1,out+count,0.f);return;}
                chunkFrames=0;chunkPeak=0;
            }
            ++n;++stats.framesRendered;
        }
    }
};
MaterialVoice::MaterialVoice(const MaterialVoiceSettings& s):impl_(std::make_unique<Impl>(s)){}
MaterialVoice::~MaterialVoice()=default;
MaterialVoice::MaterialVoice(MaterialVoice&&) noexcept=default;
MaterialVoice& MaterialVoice::operator=(MaterialVoice&&) noexcept=default;
void MaterialVoice::start(std::shared_ptr<const MonoSample> s,const MaterialVoiceParams& p,std::span<const MaterialTailMode> tail) noexcept{impl_->start(std::move(s),p,tail);}
void MaterialVoice::render(std::span<float> mono) noexcept{impl_->render(mono.data(),mono.size());}
bool MaterialVoice::finished() const noexcept{return !impl_->active;}
void MaterialVoice::stop() noexcept{impl_->active=false;}
const MaterialVoice::Stats& MaterialVoice::stats() const noexcept{return impl_->stats;}

// ---- MaterialContactLoop -----------------------------------------------------------------------------------------------
double contactGrainRateHz(const MaterialContactState& s,const MaterialContactSettings& c) noexcept{
    if(!(s.slipSpeedMPerS>0)||!(c.grainSpacingM>0))return 0;
    return std::clamp(s.slipSpeedMPerS/c.grainSpacingM,2.,600.);
}
double contactPitch(const MaterialContactState& s,const MaterialContactSettings& c) noexcept{
    if(!(s.slipSpeedMPerS>0)||!(c.referenceSpeedMPerS>0))return 1;
    return std::clamp(std::pow(s.slipSpeedMPerS/c.referenceSpeedMPerS,c.pitchExponent),.5,2.);
}
// Friction power mu N v: amplitude follows its square root against the loop's own (N_ref, v_ref) (Akay, "Acoustics of
// friction", J. Acoust. Soc. Am. 111 (2002): radiated power grows with load and sliding speed). Clamped to 4 [presentation].
double contactGain(const MaterialContactState& s,const MaterialContactSettings& c) noexcept{
    if(!(s.slipSpeedMPerS>0)||!(s.normalForceN>0)||!(c.referenceSpeedMPerS>0)||!(c.referenceForceN>0))return 0;
    return std::clamp(std::sqrt(s.normalForceN/c.referenceForceN*s.slipSpeedMPerS/c.referenceSpeedMPerS),0.,4.);
}
struct MaterialContactLoop::Impl {
    struct Grain {double position{},step{},amplitude{};std::uint32_t age{},length{};bool on{};};
    MaterialContactSettings c;std::shared_ptr<const MonoSample> sample;const float* src{};std::int64_t frames{};std::int64_t loopStart{},loopEnd{};
    std::vector<Grain> grains;Random random;Stats stats;
    double rate{},rateTarget{},pitch{1},pitchTarget{1},gain{},gainTarget{},depth{},depthTarget{},spin{},spinTarget{},glide{};
    double phase{},spinPhase{},roughness{.5},grainNorm{1};
    Biquad tone;double toneHz{};
    Impl(std::shared_ptr<const MonoSample> s,const MaterialContactSettings& settings):c(settings),sample(std::move(s)){
        c.maximumGrains=std::clamp<std::uint32_t>(c.maximumGrains,1,256);
        if(!(c.sampleRateHz>0))c.sampleRateHz=48000;
        grains.resize(c.maximumGrains);random.s=c.seed?c.seed:1;
        glide=1-std::exp(-1/(.02*c.sampleRateHz));
        if(sample&&!sample->frames.empty()&&sample->sampleRateHz>0){
            src=sample->frames.data();frames=std::int64_t(sample->frames.size());
            loopStart=0;loopEnd=frames;
            if(sample->loop&&sample->loop->endFrame>sample->loop->startFrame+16&&std::int64_t(sample->loop->endFrame)<=frames){loopStart=std::int64_t(sample->loop->startFrame);loopEnd=std::int64_t(sample->loop->endFrame);}
        }
        tone.lowPass(c.sampleRateHz,16000);toneHz=16000;
    }
    void set(const MaterialContactState& s){
        rateTarget=contactGrainRateHz(s,c);pitchTarget=contactPitch(s,c);gainTarget=contactGain(s,c);
        roughness=clamp01(s.roughness);
        depthTarget=s.rolling?clamp01(s.outOfRound):0;spinTarget=s.rolling&&s.angularRateHz>0&&std::isfinite(s.angularRateHz)?std::min(s.angularRateHz,200.):0;
        // Roughness brightens (2 to 16 kHz), a liquid film dulls (to 2 kHz) [presentation].
        double cut=2000*std::pow(8.,roughness);const double w=clamp01(s.wetness);if(w>0)cut=std::min(cut,16000*std::pow(2000./16000.,w));
        if(std::fabs(cut-toneHz)>1){const Biquad keep=tone;tone.lowPass(c.sampleRateHz,cut);tone.x1=keep.x1;tone.x2=keep.x2;tone.y1=keep.y1;tone.y2=keep.y2;toneHz=cut;}
    }
    double at(double pos)const{ // cubic Hermite inside the loop region, wrapping
        const std::int64_t span=loopEnd-loopStart;
        auto wrap=[&](std::int64_t j){j=(j-loopStart)%span;if(j<0)j+=span;return double(src[loopStart+j]);};
        const double b=std::floor(pos);const std::int64_t i=std::int64_t(b);const double t=pos-b;
        const double y0=wrap(i-1),y1=wrap(i),y2=wrap(i+1),y3=wrap(i+2);
        const double c1=.5*(y2-y0),c2=y0-2.5*y1+2*y2-.5*y3,c3=.5*(y3-y0)+1.5*(y1-y2);
        return ((c3*t+c2)*t+c1)*t+y1;
    }
    void render(float* out,std::size_t count){
        if(!src){std::fill(out,out+count,0.f);return;}
        const double fs=c.sampleRateHz;const auto length=std::max<std::uint32_t>(16,std::uint32_t(c.grainSeconds*fs));
        for(std::size_t i=0;i<count;++i){
            rate+=(rateTarget-rate)*glide;pitch+=(pitchTarget-pitch)*glide;gain+=(gainTarget-gain)*glide;depth+=(depthTarget-depth)*glide;spin+=(spinTarget-spin)*glide;
            phase+=rate/fs;
            while(phase>=1){
                phase-=1;
                Grain* g=nullptr;for(auto& x:grains)if(!x.on){g=&x;break;}
                if(!g){++stats.grainsRefused;continue;}
                const double region=double(loopEnd-loopStart);
                const double jitter=1+.03*roughness*(2*random.uniform()-1); // pitch spread of a rough surface [presentation]
                g->on=true;g->age=0;g->length=length;g->step=pitch*jitter*sample->sampleRateHz/fs;
                g->position=double(loopStart)+random.uniform()*region;
                g->amplitude=1-.5*roughness*random.uniform();
                ++stats.grainsStarted;
            }
            // Overlapping Hann grains of random phase add in power: mean power rate x length x 3/8 of one grain's peak.
            const double overlap=std::max(1.,rate*double(length)/fs*.375);
            double y=0;
            for(auto& g:grains){
                if(!g.on)continue;
                const double w=.5-.5*std::cos(2*Pi*double(g.age)/double(g.length));
                y+=g.amplitude*w*at(g.position);
                g.position+=g.step;if(++g.age>=g.length)g.on=false;
            }
            y*=gain/std::sqrt(overlap);
            if(depth>0){y*=1+depth*std::sin(spinPhase);spinPhase+=2*Pi*spin/fs;if(spinPhase>2*Pi)spinPhase-=2*Pi;}
            out[i]=float(tone(y));
        }
    }
};
MaterialContactLoop::MaterialContactLoop(std::shared_ptr<const MonoSample> s,const MaterialContactSettings& c):impl_(std::make_unique<Impl>(std::move(s),c)){}
MaterialContactLoop::~MaterialContactLoop()=default;
MaterialContactLoop::MaterialContactLoop(MaterialContactLoop&&) noexcept=default;
MaterialContactLoop& MaterialContactLoop::operator=(MaterialContactLoop&&) noexcept=default;
void MaterialContactLoop::set(const MaterialContactState& s) noexcept{impl_->set(s);}
void MaterialContactLoop::render(std::span<float> mono) noexcept{impl_->render(mono.data(),mono.size());}
const MaterialContactLoop::Stats& MaterialContactLoop::stats() const noexcept{return impl_->stats;}
}

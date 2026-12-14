// Material DSP (marathon_spatial/physics/MaterialVoice.hpp). Everything renders offline into memory; no test opens an audio device.
// Printed numbers are measurements; they say nothing about how anything sounds.
#include "marathon_spatial/physics/MaterialVoice.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <numbers>
#include <vector>

using namespace mspatial::physics;
namespace {
constexpr double Pi=std::numbers::pi,Fs=48000;
int failures=0;
void check(bool ok,const char* what){if(!ok){++failures;std::printf("FAIL: %s\n",what);}}
double cents(double a,double b){return 1200*std::log2(a/b);}
double threadSeconds(){timespec t{};clock_gettime(CLOCK_THREAD_CPUTIME_ID,&t);return double(t.tv_sec)+1e-9*double(t.tv_nsec);}
struct Partial {double hz,xi,amplitude;};
// A struck object as recorded: decaying partials, an optional noise burst, a 1 ms raised-cosine onset.
std::shared_ptr<MonoSample> recording(std::vector<Partial> partials,double seconds,double noise=0,std::uint64_t seed=7){
    auto s=std::make_shared<MonoSample>();s->sampleRateHz=Fs;s->frames.resize(std::size_t(seconds*Fs));
    std::uint64_t r=seed;auto uniform=[&]{r=r*6364136223846793005ull+1442695040888963407ull;return double(r>>11)*(1./9007199254740992.)*2-1;};
    for(std::size_t i=0;i<s->frames.size();++i){
        const double t=double(i)/Fs;double v=0;
        for(const auto& p:partials)v+=p.amplitude*std::exp(-p.xi*2*Pi*p.hz*t)*std::sin(2*Pi*p.hz*std::sqrt(1-p.xi*p.xi)*t);
        v+=noise*std::exp(-t/.012)*uniform();
        v*=t<.001?.5-.5*std::cos(Pi*t/.001):1.;
        s->frames[i]=float(.5*v);
    }
    return s;
}
// A scrape loop as recorded: steady noise with a weak resonance, looped whole.
std::shared_ptr<MonoSample> stationary(double seconds){
    auto s=std::make_shared<MonoSample>();s->sampleRateHz=Fs;s->frames.resize(std::size_t(seconds*Fs));
    std::uint64_t r=11;double y1=0;
    for(std::size_t i=0;i<s->frames.size();++i){r=r*6364136223846793005ull+1442695040888963407ull;const double u=double(r>>11)*(1./9007199254740992.)*2-1;
        y1=.9*y1+.1*u;s->frames[i]=float(.3*u+.5*y1+.05*std::sin(2*Pi*700*double(i)/Fs));}
    s->loop=LoopRegion{0,s->frames.size()};return s;
}
std::vector<float> renderAll(MaterialVoice& v,std::size_t maximum,std::size_t block=512){
    std::vector<float> out;std::vector<float> b(block);
    while(out.size()<maximum&&!v.finished()){v.render(b);out.insert(out.end(),b.begin(),b.end());}
    return out;
}
std::vector<float> slice(const std::vector<float>& x,double from,double to){
    const auto a=std::min(x.size(),std::size_t(from*Fs)),b=std::min(x.size(),std::size_t(to*Fs));return {x.begin()+std::ptrdiff_t(a),x.begin()+std::ptrdiff_t(b)};}
double rmsDb(const std::vector<float>& x){double e=0;for(float v:x)e+=double(v)*v;return 10*std::log10(e/double(std::max<std::size_t>(1,x.size()))+1e-30);}
// Slope of the 10 ms RMS envelope in dB/s between two times (least squares).
double decaySlope(const std::vector<float>& x,double from,double to){
    double st=0,sd=0,stt=0,sx=0,c=0;
    for(double t=from;t+.01<=to;t+=.01){const double d=rmsDb(slice(x,t,t+.01));st+=t;sd+=d;stt+=t*t;sx+=t*d;++c;}
    return (c*sx-st*sd)/(c*stt-st*st);
}
}

int main(){
    // ---- Measurement -------------------------------------------------------------------------------------------------
    {
        const auto r=recording({{440,.0005,1},{1213,.001,.6},{2660,.002,.3}},1.5,.3);
        const auto a=analyzeRecording(r->frames,Fs);
        std::printf("analysis: f0 %.4f Hz (%.4f cents off 440), prominence %.1f dB, centroid %.0f Hz, attack %.1f ms, T60 %.3f s\n",
            a.fundamentalHz,cents(a.fundamentalHz,440*std::sqrt(1-.0005*.0005)),a.confidenceDb,a.centroidHz,1e3*a.attackSeconds,a.decay60Seconds);
        check(std::fabs(cents(a.fundamentalHz,440*std::sqrt(1-.0005*.0005)))<.1,"a recording's fundamental is measured within 0.1 cent");
        check(a.confidenceDb>=MinimumFundamentalConfidenceDb,"a ringing partial is prominent");
        // T60 of a single partial: ln(1000) / (xi omega); at xi 0.003 and 440 Hz, 0.833 s.
        const auto ring=recording({{440,.003,1}},2);const double t60=std::log(1000.)/(.003*2*Pi*440);
        const auto d=analyzeRecording(ring->frames,Fs);
        std::printf("decay: T60 %.3f s against ln(1000) / (xi omega) = %.3f s\n",d.decay60Seconds,t60);
        check(std::fabs(d.decay60Seconds/t60-1)<.05,"a partial's T60 is measured within 5 %");
        std::vector<float> noise(48000);std::uint64_t s=3;for(auto& v:noise){s=s*6364136223846793005ull+1;v=float(double(s>>11)*(1./9007199254740992.)-.5);}
        const auto n=analyzeRecording(noise,Fs);
        std::printf("analysis of white noise: prominence %.1f dB (not trusted under %.0f)\n",n.confidenceDb,MinimumFundamentalConfidenceDb);
        check(n.confidenceDb<MinimumFundamentalConfidenceDb,"noise has no trusted fundamental");
    }
    // ---- 1. Re-pitch to the object's own lowest mode ------------------------------------------------------------------
    {
        const auto r=recording({{440,.0004,1},{1213,.001,.5}},1.5);
        const auto a=analyzeRecording(r->frames,Fs);
        double worst=0;
        for(const double target:{110.,261.63,523.25,1046.5,1700.}){
            MaterialEventState e;e.recordingFundamentalHz=a.fundamentalHz;e.recordingConfidenceDb=a.confidenceDb;e.objectLowestModeHz=target;
            auto p=materialVoiceParams(e);p.tailMix=0;
            MaterialVoice v;v.start(r,p,{});
            const auto out=renderAll(v,std::size_t(8*Fs));
            const auto b=analyzeRecording(out,Fs);
            const double err=cents(b.fundamentalHz,target);worst=std::max(worst,std::fabs(err));
            std::printf("re-pitch 440 -> %.2f Hz: ratio %.5f, measured %.4f Hz, %.4f cents\n",target,p.pitchRatio,b.fundamentalHz,err);
        }
        check(worst<1,"the re-pitch matches the object's lowest mode within a cent");
        MaterialEventState noisy;noisy.recordingFundamentalHz=440;noisy.recordingConfidenceDb=5;noisy.objectLowestModeHz=880;
        check(materialVoiceParams(noisy).pitchRatio==1,"an untrusted fundamental is not re-pitched");
    }
    // ---- 2. Brightness rises with impact speed ------------------------------------------------------------------------
    {
        const auto r=recording({{700,.002,.6},{1900,.003,.4},{4100,.004,.3}},.6,1.);
        double last=0,lastHf=0;bool rising=true;
        for(const double k:{.125,.25,.5,1.,2.,4.,8.}){
            MaterialEventState e;e.impactSpeedMPerS=k;e.referenceSpeedMPerS=1;e.contactSeconds=2e-4*std::pow(1/k,.2);
            auto p=materialVoiceParams(e);p.tailMix=0;
            MaterialVoice v;v.start(r,p,{});const auto out=renderAll(v,std::size_t(2*Fs));
            const double c=spectralCentroidHz(out,Fs),hf=energyAboveHz(out,Fs,4000);
            std::printf("speed %.3f x reference: tilt %+.2f dB at %.0f Hz, transient x%.3f, centroid %.0f Hz, energy above 4 kHz %.2f %%\n",k,p.tiltDb,p.tiltCornerHz,p.transientGain,c,100*hf);
            if(c<=last||hf<=lastHf)rising=false;last=c;lastHf=hf;
        }
        check(rising,"brightness (centroid and the share above 4 kHz) rises monotonically with impact speed");
        check(std::fabs(hertzDurationRatio(32,1)-.5)<1e-12,"Hertz duration falls as v^-1/5");
    }
    // ---- 3, 4. Hybrid tail and a damaged plate ------------------------------------------------------------------------
    {
        ModalBody plate;plate.shape=ModalShape::Plate;plate.size={.4f,.3f,.003f};plate.material={200e9,7850,.29,.002};plate.maximumModes=24;
        const auto model=analyticModalModel(plate);
        const auto sample=nearestModalSample(model,{.07f,.05f,0});
        std::vector<MaterialTailMode> modes(24);modes.resize(materialTailFromModel(model,sample,1e-4,modes));
        const double lowest=lowestExcitedModeHz(model,sample);
        // The recording: a differently sized plate of the same class, so its partials are not the object's.
        std::vector<Partial> parts;for(const auto& m:modes)parts.push_back({m.frequencyHz*1.31,m.dampingRatio,m.amplitude/std::fabs(modes[0].amplitude)*.3});
        auto r=recording(parts,1.2,.2);
        const auto a=analyzeRecording(r->frames,Fs);
        std::printf("plate: %zu tail modes, lowest excited %.1f Hz, recording f0 %.1f Hz\n",modes.size(),lowest,a.fundamentalHz);
        auto render=[&](double damage){
            MaterialEventState e;e.recordingFundamentalHz=a.fundamentalHz;e.recordingConfidenceDb=a.confidenceDb;e.objectLowestModeHz=lowest;e.damage=damage;e.seed=11;
            MaterialVoice v;v.start(r,materialVoiceParams(e),modes);const auto out=renderAll(v,std::size_t(4*Fs));
            return std::pair{out,v.stats()};};
        const auto [intact,si]=render(0);const auto [damaged,sd]=render(1);
        const double slopeIntact=decaySlope(intact,.1,.4),slopeDamaged=decaySlope(damaged,.1,.4);
        // Energy away from every tail mode (outside +-3 % of each): partials the intact plate does not have.
        auto foreign=[&](const std::vector<float>& x){
            const auto w=slice(x,.06,.3);const auto ps=powerSpectrum(w,Fs,1<<15);double total=0,away=0;
            for(std::size_t k=1;k<ps.power.size();++k){
                const double f=double(k)*ps.binHz;if(f<60||f>16000)continue;
                total+=ps.power[k];bool near=false;for(const auto& m:modes)if(std::fabs(f/m.frequencyHz-1)<.03)near=true;if(!near)away+=ps.power[k];}
            return away/total;};
        const double fi=foreign(intact),fd=foreign(damaged);
        std::printf("intact plate: decay %.1f dB/s, share away from its modes %.2f %%; damaged: decay %.1f dB/s, share away %.2f %%, %llu buzz ticks\n",
            slopeIntact,100*fi,slopeDamaged,100*fd,(unsigned long long)sd.buzzTicks);
        check(slopeDamaged<1.5*slopeIntact,"a damaged plate's tail decays faster");
        check(fd>3*fi&&fd>.01,"a damaged plate adds partials of its own");
        // The tail is the object's: after the crossfade, the strongest component is one of its modes.
        const auto late=slice(intact,.1,.6);
        const auto la=analyzeRecording(late,Fs);
        bool isMode=false;for(const auto& m:modes)if(std::fabs(cents(la.fundamentalHz,m.frequencyHz))<10)isMode=true;
        std::printf("tail after the crossfade: lowest strong partial %.1f Hz (a plate mode: %s)\n",la.fundamentalHz,isMode?"yes":"no");
        check(isMode,"the tail rings at the struck object's modes");
        // Contents: a filled shell rings less and shorter.
        MaterialEventState e;e.recordingFundamentalHz=a.fundamentalHz;e.recordingConfidenceDb=a.confidenceDb;e.objectLowestModeHz=lowest;e.fill=1;
        MaterialVoice v;v.start(r,materialVoiceParams(e),modes);const auto filled=renderAll(v,std::size_t(4*Fs));
        const double hollowDb=rmsDb(slice(intact,.2,.5)),filledDb=rmsDb(slice(filled,.2,.5));
        std::printf("hollow vs filled, 200-500 ms: %.1f vs %.1f dB\n",hollowDb,filledDb);
        check(filledDb<hollowDb-10,"a filled body rings at least 10 dB less after 200 ms");
        // Hot metal ticks as it cools; cold metal does not.
        MaterialEventState hot=e;hot.fill=0;hot.thermalTicks=true;hot.temperatureK=700;
        MaterialVoice vh;vh.start(r,materialVoiceParams(hot),modes);(void)renderAll(vh,std::size_t(4*Fs));
        std::printf("hot plate (700 K): %llu thermal ticks; cold: %llu\n",(unsigned long long)vh.stats().thermalTicks,(unsigned long long)si.thermalTicks);
        check(vh.stats().thermalTicks>0&&si.thermalTicks==0,"a hot metal ticks and a cold one does not");
    }
    // ---- 5. A wet contact loses its high band ------------------------------------------------------------------------
    {
        const auto r=recording({{900,.002,.5},{2700,.003,.4},{6100,.004,.3},{9800,.005,.2}},.6,1.);
        auto hf=[&](double wet,double foam){
            MaterialEventState e;e.wetness=wet;e.foam=foam;auto p=materialVoiceParams(e);p.tailMix=0;
            MaterialVoice v;v.start(r,p,{});const auto out=renderAll(v,std::size_t(2*Fs));
            double e4=0;{const double share=energyAboveHz(out,Fs,4000);double all=0;for(float x:out)all+=double(x)*x;e4=share*all;}
            return std::pair{10*std::log10(e4+1e-30),p.highCutHz};};
        const auto [dry,c0]=hf(0,0);const auto [half,c1]=hf(.5,0);const auto [wet,c2]=hf(1,0);const auto [foam,c3]=hf(0,1);
        std::printf("energy above 4 kHz: dry %.1f dB; wet 0.5 %.1f dB (cut %.0f Hz); wet 1 %.1f dB (cut %.0f Hz); foam 1 %.1f dB (cut %.0f Hz)\n",dry,half,c1,wet,c2,foam,c3);
        check(dry-wet>=12,"a fully wet contact loses at least 12 dB above 4 kHz");
        check(dry-half>=3&&dry-half<dry-wet,"a half-wet contact loses less");
        check(dry-foam>dry-wet,"foam dulls more than water");
        (void)c0;
    }
    // ---- Cosserat line: pitch follows sqrt(tension) ------------------------------------------------------------------
    {
        const auto r=recording({{300,.0003,1},{600,.0005,.4}},1.5);
        const auto a=analyzeRecording(r->frames,Fs);
        double worst=0;
        for(const double k:{.5,1.,2.,4.,9.}){
            MaterialEventState e;e.recordingFundamentalHz=a.fundamentalHz;e.recordingConfidenceDb=a.confidenceDb;e.tensionN=1000*k;e.referenceTensionN=1000;
            auto p=materialVoiceParams(e);p.tailMix=0;
            MaterialVoice v;v.start(r,p,{});const auto out=renderAll(v,std::size_t(8*Fs));
            const double f=analyzeRecording(out,Fs).fundamentalHz,err=cents(f,a.fundamentalHz*std::sqrt(k));worst=std::max(worst,std::fabs(err));
            std::printf("cable at %.1f x reference tension: %.3f Hz, sqrt law %.3f Hz, %.4f cents\n",k,f,a.fundamentalHz*std::sqrt(k),err);
        }
        check(worst<1,"a cable's pitch follows sqrt(tension) within a cent");
    }
    // ---- Scrapes: grain rate tracks slip speed -----------------------------------------------------------------------
    {
        auto loop=stationary(2);
        MaterialContactSettings cs;cs.seed=3;
        double worst=0;
        for(const double slip:{.05,.2,.5,1.,2.,4.}){
            MaterialContactLoop l(loop,cs);MaterialContactState st;st.slipSpeedMPerS=slip;st.normalForceN=50;st.roughness=.5;l.set(st);
            std::vector<float> b(480);double sum=0;
            for(int i=0;i<200;++i){l.render(b);for(float x:b)sum+=double(x)*x;} // 2 s
            const double measured=double(l.stats().grainsStarted)/2,expected=contactGrainRateHz(st,cs);
            // The rate glides in over 20 ms from zero: 1 - (time constant / 2 s) of the expected count.
            // Counted in whole grains: within one grain or 2 %, whichever is larger.
            const double err=std::fabs(measured*2-expected*2*(1-.02/2))/std::max(1.,.02*expected*2);worst=std::max(worst,err);
            std::printf("scrape at %.2f m/s: %.1f grains/s (slip / spacing %.1f), pitch %.3f, gain %.3f, level %.1f dB, refused %llu\n",
                slip,measured,expected,contactPitch(st,cs),contactGain(st,cs),10*std::log10(sum/96000+1e-30),(unsigned long long)l.stats().grainsRefused);
        }
        check(worst<=1,"a scrape's grain rate tracks slip speed within 2 % (or one grain)");
        MaterialContactState still;check(contactGain(still,cs)==0&&contactGrainRateHz(still,cs)==0,"no slip, no scrape");
    }
    // ---- Determinism ---------------------------------------------------------------------------------------------------
    {
        ModalBody plate;plate.shape=ModalShape::Plate;plate.size={.3f,.2f,.002f};plate.material={70e9,2700,.33,.003};
        const auto model=analyticModalModel(plate);
        std::vector<MaterialTailMode> modes(24);modes.resize(materialTailFromModel(model,3,2e-4,modes));
        const auto r=recording({{520,.002,1},{1400,.003,.5}},.8,.5);
        MaterialEventState e;e.recordingFundamentalHz=520;e.recordingConfidenceDb=30;e.objectLowestModeHz=lowestExcitedModeHz(model,3);
        e.impactSpeedMPerS=3;e.contactSeconds=1e-4;e.damage=.5;e.wetness=.3;e.looseness=.6;e.thermalTicks=true;e.temperatureK=600;e.seed=99;
        const auto p=materialVoiceParams(e);
        MaterialVoice a,b;a.start(r,p,modes);b.start(r,p,modes);
        const auto x=renderAll(a,std::size_t(4*Fs),64),y=renderAll(b,std::size_t(4*Fs),1000);
        const std::size_t n=std::min(x.size(),y.size());
        check(n>0&&std::memcmp(x.data(),y.data(),n*sizeof(float))==0,"the same event gives the same bytes, at any block size");
        MaterialEventState other=e;other.seed=100;MaterialVoice c;c.start(r,materialVoiceParams(other),modes);
        const auto z=renderAll(c,std::size_t(4*Fs),64);
        check(std::memcmp(x.data(),z.data(),std::min(x.size(),z.size())*sizeof(float))!=0,"another seed gives another rattle");
        std::printf("determinism: %zu frames identical across block sizes 64 and 1000\n",n);
        auto loop=stationary(1);
        MaterialContactLoop l1(loop,{}),l2(loop,{});MaterialContactState st;st.slipSpeedMPerS=1.3;st.normalForceN=80;st.rolling=true;st.angularRateHz=6;l1.set(st);l2.set(st);
        std::vector<float> o1(48000),o2(48000);l1.render(o1);for(std::size_t i=0;i<48000;i+=300)l2.render(std::span<float>(o2).subspan(i,300));
        check(std::memcmp(o1.data(),o2.data(),o1.size()*sizeof(float))==0,"a contact loop gives the same bytes at any block size");
    }
    // ---- Cost per voice (M5 dev machine evidence only; not M3) --------------------------------------------------------
    {
        ModalBody plate;plate.shape=ModalShape::Plate;plate.size={.5f,.4f,.004f};plate.material={200e9,7850,.29,.002};plate.maximumModes=32;
        const auto model=analyticModalModel(plate);
        std::vector<MaterialTailMode> modes(32);modes.resize(materialTailFromModel(model,2,1e-4,modes));
        const auto r=recording({{410,.002,1},{1100,.003,.5}},1.,.5);
        MaterialEventState e;e.recordingFundamentalHz=410;e.recordingConfidenceDb=30;e.objectLowestModeHz=410*1.37;e.impactSpeedMPerS=2;e.contactSeconds=1e-4;
        e.damage=.4;e.wetness=.3;e.seed=5;
        const auto p=materialVoiceParams(e);
        auto pd=p;pd.pitchRatio=3.5; // the worst case: the widest anti-aliasing kernel
        std::vector<float> b(512);
        for(const auto& [name,params]:{std::pair{"typical (ratio 1.37, 32 modes, rattle, high cut)",p},std::pair{"worst (ratio 3.5)",pd}}){
            constexpr int Voices=48;std::vector<MaterialVoice> voices(Voices);
            for(auto& v:voices)v.start(r,params,modes);
            const double t0=threadSeconds();std::uint64_t frames=0;
            for(int block=0;block<94;++block)for(auto& v:voices){v.render(b);frames+=b.size();} // 1 s of 48 voices
            const double cpu=threadSeconds()-t0;
            std::printf("cost, %s: %.1f ns per voice-frame; 48 voices for 1 s of audio: %.1f ms of thread CPU (%.2f %% of one core)\n",
                name,1e9*cpu/double(frames),1e3*cpu*Fs/double(frames)*48,100*cpu*Fs/double(frames)*48);
            check(cpu*Fs/double(frames)*48<.25,"48 material voices fit in a quarter of one core");
        }
        auto loop=stationary(1);
        std::vector<MaterialContactLoop> loops;for(int i=0;i<16;++i)loops.emplace_back(loop,MaterialContactSettings{});
        MaterialContactState st;st.slipSpeedMPerS=2;st.normalForceN=80;for(auto& l:loops)l.set(st);
        const double t0=threadSeconds();std::uint64_t frames=0;
        for(int block=0;block<94;++block)for(auto& l:loops){l.render(b);frames+=b.size();}
        const double cpu=threadSeconds()-t0;
        std::printf("cost, contact loop at 200 grains/s: %.1f ns per voice-frame (%.2f %% of one core per loop)\n",1e9*cpu/double(frames),100*cpu*Fs/double(frames));
    }
    std::printf(failures?"material_dsp: %d FAILED\n":"material_dsp: all passed\n",failures);
    return failures?1:0;
}

// cardsynth: the handheld Orca's sound engines (Lamina: MACRO 50 shapes, FM4, HYPER chords, DRUM 24 models), ported to the Cardputer.
// Made from the Orca handheld project's sound engines (its engine.hpp + drums.hpp), then cut down for the chip:
// no sampler / drone (no files yet), phases in float (the chip has no float unit), no floors, no shared effect buses.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <new>
#ifdef ESP_PLATFORM
#include <esp_attr.h>
#define CS_HOT IRAM_ATTR      /* the per-sample code runs from the chip's internal RAM, not through the flash cache */
#else
#define CS_HOT
#endif
#define CS_INL inline __attribute__((always_inline))   /* small helpers are folded into the sample loops: a call costs more than they do on the chip */
namespace cs {
/* floor without libm: floorf is slow on the chip (~0.6 us); same result for any value a synth uses */
static CS_INL float ffloor(float x) { int k = (int)x; return (float)(k - (x < (float)k ? 1 : 0)); }

#include <cmath>
#include <algorithm>
#include <cstdint>

constexpr int N_DRUM_MODEL=24,N_DRUM_STYLE=6;
static const char* kDrumModel[N_DRUM_MODEL]={"SUB KICK","PUNCH KICK","808 BASS","FM KICK","ANALOG SNARE","MODAL SNARE","FM SNARE","CLAP","BRUSH","CLOSED HAT","OPEN HAT","METAL HAT","RIDE","CRASH","LOW TOM","HIGH TOM","RIMSHOT","COWBELL","CLAVE","SHAKER","CONGA","WOOD BLOCK","FM PERC","GLITCH"};
static const char* kDrumStyle[N_DRUM_STYLE]={"AMBIENT","DOWNTEMPO","IDM","DNB","DRILL","BOOM BAP"};
struct DrumPatch {
    float fm=.3f,pitchDrop=.45f,pitchTime=.025f,glide=.08f;
    float sampleMix=0,sampleTune=0,sampleStart=0,sampleLength=1,sampleDecay=1;
    float probability=1,swing=0,humanMs=0,delayMs=0,rollFade=.85f;
    uint8_t pitched=0,choke=0,bits=16,reduce=1,rolls=1,rollDiv=1;
};
static int drumModel(float p){return std::max(0,std::min(N_DRUM_MODEL-1,int(p*N_DRUM_MODEL)));}
static float drumHz(int model,float tune){
    float lo=model<4?24.f:model<7?100.f:model==14?45.f:model==15?110.f:model==20?100.f:180.f;
    float hi=model<4?150.f:model<7?400.f:model==14?240.f:model==15?700.f:model==20?600.f:1800.f;
    return lo*std::pow(hi/lo,std::max(0.f,std::min(1.f,tune)));
}
static float drumDecay(float p){return .025f*std::pow(240.f,std::max(0.f,std::min(1.f,p)));}
static float drumTable[2049];
/* tanh from a table: the library tanh costs about a microsecond on the chip; this matches it to about 1e-5 */
static float gTanh[1026]; static bool gTanhReady = false;
static void tanhInit() { if (gTanhReady) return; for (int i = 0; i < 1026; i++) gTanh[i] = std::tanh(i * (8.f / 1024.f)); gTanhReady = true; }
static CS_INL float ftanh(float x) { float a = x < 0 ? -x : x; if (a >= 8.f) return x < 0 ? -1.f : 1.f; float q = a * 128.f; int i = (int)q; float y = gTanh[i] + (gTanh[i + 1] - gTanh[i]) * (q - i); return x < 0 ? -y : y; }
static void drumInit(){tanhInit();for(int i=0;i<=2048;i++)drumTable[i]=std::sin(6.283185307f*i/2048.f);}
static CS_INL float drumSin(float phase){phase-=ffloor(phase);float x=float(phase)*2048;int i=int(x);return drumTable[i]+(drumTable[i+1]-drumTable[i])*(x-i);}
constexpr int N_DRUM_FACTORY=16;
static const int kDrumFactoryModel[N_DRUM_FACTORY]={0,1,2,3,4,5,6,7,8,9,10,11,12,14,16,22};
static const int kDrumModelStyle[N_DRUM_MODEL]={0,3,4,2,3,1,2,5,0,3,1,2,1,0,1,3,4,2,1,5,1,0,2,2};
static const char* kDrumFactoryName[N_DRUM_FACTORY]={"DEEP KICK","PUNCH KICK","SLIDING 808","FM THUMP","ANALOG SNAP","WOOD SNARE","FM CRACK","DRY CLAP","SOFT BRUSH","TIGHT HAT","OPEN HAT","RING HAT","DARK RIDE","LOW TOM","DRY RIM","FM KNOCK"};
struct DrumState {
    float ph[6]={};uint32_t rng=1;float amp=0,ampStart=0,env=1,noiseEnv=1,pitchEnv=1;
    float decayMul=1,noiseMul=1,pitchMul=1,attack=1,attackMul=1,hz=55,targetHz=55,glideMul=0;
    float outputLow=0,low=0,band=0,lastNoise=0,toneK=.3f,held=0,dc=0,last=0,chokeGain=1,quantSteps=32768,layerEnv=1,layerMul=1;int heldN=0;bool choked=false,legato=false;
    float configured[8]={-1,-1,-1,-1,-1,-1,-1,-1},noiseLP=0,noiseHP=0,metalLP=0,metalHP=0,noiseLPK=0,noiseHPK=0,snapEnv=1,snapMul=1;
    float tuneKey=-1,baseHzCache=55,pitchFactorCache=1,sampleTuneKey=999,sampleRatioCache=1;int tuneModel=-1,tuneMode=-1,sampleKey=-2;
    void configure(const float* p,const DrumPatch& d,float sr){int model=drumModel(p[0]);
        float keys[8]={p[2],p[6],d.pitchTime,d.glide,d.sampleDecay,float(d.bits),sr,float(model)};
        bool same=true;for(int i=0;i<8;i++)same&=keys[i]==configured[i];if(same)return;std::copy(keys,keys+8,configured);
        float duration=drumDecay(p[2]);decayMul=std::exp(-6.f/(sr*duration));
        float noiseRatio=model==4?1.1f:model==5?1.4f:model==6?.85f:.65f;
        noiseMul=std::exp(-6.f/(sr*duration*noiseRatio));pitchMul=std::exp(-6.f/(sr*std::max(.001f,d.pitchTime)));
        attackMul=std::exp(-1.f/(sr*(model>=9&&model<=11?.00018f:.0006f)));
        toneK=1-std::exp(-6.2831853f*(300.f+15000.f*p[6]*p[6])/sr);
        quantSteps=std::pow(2.f,std::max(4,int(d.bits))-1);invQuant=1.f/quantSteps;layerMul=std::exp(-1.f/(sr*std::max(.01f,d.sampleDecay)));
        glideMul=d.glide<=.001f?0.f:std::exp(-1.f/(sr*d.glide*.2f));snapMul=std::exp(-1.f/(sr*.003f));
        noiseLPK=1-std::exp(-6.2831853f*(model>=9&&model<=11?14000.f:9000.f)/sr);
        noiseHPK=1-std::exp(-6.2831853f*(model>=9&&model<=11?3500.f:model==5?1000.f:1500.f)/sr);
    }
    CS_INL float noise(){rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;return (rng>>8)*(2.f/16777215.f)-1.f;}
    int pModel=-1; float pModelKey=-1, invQuant=1.f/32768.f, drvKey=-1, drvInv=1;
    float process(const float* p,const DrumPatch& d,float sr,float isr_){
        if(p[0]!=pModelKey){pModelKey=p[0];pModel=drumModel(p[0]);} int model=pModel;hz=targetHz+(hz-targetHz)*glideMul;env*=decayMul;noiseEnv*=noiseMul;pitchEnv*=pitchMul;attack*=attackMul;
        snapEnv*=snapMul;layerEnv*=layerMul;amp=(1-attack)*env+ampStart*attack;float n=noise();low+=(n-low)*toneK;float bright=n-low;
        float f=std::min(sr*.15f,hz*(1+(legato||model>=9&&model<=11?0.f:d.pitchDrop)*pitchEnv*(model<4?12.f:2.f)));
        static const float ratios[6]={1.f,1.342f,1.893f,2.713f,3.447f,4.119f};
        static const float snareRatios[6]={1,1.833333f,2.135f,2.653f,3.156f,4.06f};
        static const float hatRatios[6]={1,1.4471f,1.617f,2.095f,2.773f,3.529f};
        int count=model==0||model==2?1:model==3||model==6||model>=22?2:model==1||model==4||model==14||model==15||model==20?3:model==16||model==18?4:model==7||model==8||model==19?0:6;
        for(int i=0;i<count;i++){float ratio=model>=4&&model<=6?snareRatios[i]:model>=9&&model<=11?hatRatios[i]:ratios[i];ph[i]+=f*ratio*isr_;ph[i]-=ffloor(ph[i]);}

        float body=p[3],snap=p[4],noiseAmt=p[5],x=0;
        float fundamental=count?drumSin(ph[0]):0,fm=0;if(model==3||model==6||model>=22)fm=drumSin(ph[0]+drumSin(ph[1])*d.fm*(1+4*env));
        if(model<4){x=(model==3?fm:fundamental)*(.45f+.55f*body)*amp;float click=bright*(noiseEnv*noiseEnv*noiseEnv)*snap*.35f;if(model==1)click+=drumSin(ph[2])*pitchEnv*snap*.3f;if(model==2)x+=drumSin(ph[0]*2)*amp*body*.12f;x+=click;}
        else if(model<7){
            noiseLP+=(n-noiseLP)*noiseLPK;noiseHP+=(noiseLP-noiseHP)*noiseHPK;float wire=noiseLP-noiseHP;
            float shell=model==4?fundamental*.65f+drumSin(ph[1])*.35f:model==5?fundamental*.55f+drumSin(ph[2])*.25f*env+drumSin(ph[3])*.13f*env*env+drumSin(ph[5])*.07f*env*env:fm;
            if(model==5)wire*=.8f+.2f*drumSin(ph[1]);
            x=shell*body*amp*.85f+wire*noiseEnv*(.1f+.9f*noiseAmt)+wire*snapEnv*snap*.35f;
        }
        else if(model==7){float gate=0;float t=std::max(0.f,-std::log(std::max(pitchEnv,1e-12f))*d.pitchTime/6.f);for(int j=0;j<3;j++){float dt=t-j*(.008f+snap*.012f);if(dt>=0)gate+=std::exp(-dt/(.005f+j*.008f));}x=bright*(gate*.3f+noiseEnv*body*.4f)*(.3f+noiseAmt);}
        else if(model==8){x=low*amp*(.3f+noiseAmt)+bright*noiseEnv*snap*.2f;}
        else if(model<=13){
            if(model<=11){
                float metal=0;if(model==11)metal=drumSin(ph[0])*drumSin(ph[2])*.65f+drumSin(ph[1])*drumSin(ph[4])*.35f;
                else for(int i=0;i<6;i++)metal+=(ph[i]<.5f?1.f:-1.f)/6;
                metalLP+=(metal-metalLP)*noiseLPK;metalHP+=(metalLP-metalHP)*noiseHPK;
                noiseLP+=(n-noiseLP)*noiseLPK;noiseHP+=(noiseLP-noiseHP)*noiseHPK;float air=noiseLP-noiseHP;
                x=((metalLP-metalHP)*(.35f+.65f*body)+air*noiseAmt*.25f)*amp+air*snapEnv*snap*.04f;
            }else{float metal=0;for(int i=0;i<6;i++)metal+=(ph[i]<.5f?1.f:-1.f)/6;band+=(metal-band)*.15f;float ring=(metal-band)*(.3f+body)+bright*(.1f+noiseAmt*.6f);ring+=(drumSin(ph[1])+drumSin(ph[3]))*.15f*body;x=ring*amp;}
        }
        else if(model==14||model==15||model==20){x=(fundamental+.3f*drumSin(ph[1])+.12f*drumSin(ph[2]))*amp*(.5f+body*.5f)+bright*noiseEnv*noiseAmt*.1f;}
        else if(model==16){x=(drumSin(ph[1])+drumSin(ph[3])*.5f)*amp*.65f+bright*noiseEnv*snap*.4f;}
        else if(model==17){float a=ph[0]<.5f?1.f:-1.f,b=ph[2]<.5f?1.f:-1.f;x=(a+b)*amp*(.2f+.2f*body)+bright*noiseEnv*snap*.05f;}
        else if(model==18||model==21){x=(model==18?fundamental+drumSin(ph[3])*.12f:fundamental*.55f+drumSin(ph[2])*.45f+drumSin(ph[5])*.18f)*amp*(.5f+body*.3f);}
        else if(model==19){x=(bright*(.3f+noiseAmt)+low*body*.2f)*amp;}
        else if(model==22){x=fm*amp*(.4f+body*.4f)+bright*noiseEnv*noiseAmt*.15f;}
        else{x=(fm*.5f+bright*noiseAmt*.4f)*(pitchEnv>.15f?1.f:noiseEnv)*amp;}
        outputLow+=(x-outputLow)*toneK;x=outputLow;
        if(p[7]!=drvKey){drvKey=p[7];drvInv=1.f/(1+2*p[7]);} x=ftanh(x*(1+8*p[7]))*drvInv;
        if(++heldN>=std::max(1,int(d.reduce))){heldN=0;held=std::round(x*quantSteps)*invQuant;}x=held;
        float y=x-last+.995f*dc;last=x;dc=y;return y;
    }
};
struct DrumPreset {float p[8];DrumPatch drum;};
static DrumPreset drumPreset(int style,int model){
    DrumPreset v{{(model+.5f)/N_DRUM_MODEL,.45f,.36f,.75f,.45f,.5f,.7f,.08f},{}};
    if(model<4){v.p[5]=.1f;v.p[2]=model==2?.87f:.52f;v.p[1]=.4f;}
    if(model==7)v.p[2]=.35f;if(model==8)v.p[2]=.6f;
    if(model==9||model==11||model==19)v.p[2]=.16f;
    if(model==10)v.p[2]=.48f;if(model==12){v.p[2]=.68f;v.p[3]=.9f;v.p[5]=.25f;}if(model==13){v.p[2]=.85f;v.p[3]=.5f;v.p[5]=.85f;}
    if(model>=16&&model<=21)v.p[2]=.24f;
    if(model>=9&&model<=11)v.drum.choke=1;
    if(style==0){v.p[4]=.15f;v.p[6]=.45f;v.p[2]=std::min(1.f,v.p[2]+.15f);v.drum.fm=.15f;}
    if(style==1){v.p[6]=.58f;v.p[7]=.18f;v.drum.swing=.12f;v.drum.humanMs=4;}
    if(style==2){v.p[7]=.2f;v.drum.fm=.8f;v.drum.bits=12;v.drum.reduce=2;}
    if(style==3){v.p[2]*=.72f;v.p[4]=.85f;v.p[6]=.85f;v.p[7]=.18f;}
    if(style==4){v.p[1]=.35f;v.p[4]=.7f;v.p[6]=.9f;if(model==2){v.drum.pitched=1;v.drum.choke=2;v.drum.glide=.12f;v.p[1]=.5f;v.p[2]=.9f;}}
    if(style==5){v.p[6]=.52f;v.p[7]=.3f;v.drum.bits=12;v.drum.reduce=2;v.drum.swing=.22f;v.drum.humanMs=6;}
    if(model>=4&&model<=6){
        static const float tune[6]={.25f,.45f,.8f,.6f,.7f,.35f},decay[6]={.45f,.5f,.28f,.4f,.27f,.43f},body[6]={.45f,.8f,.35f,.85f,.35f,.9f},snap[6]={.12f,.38f,.85f,.95f,.9f,.55f},noise[6]={.35f,.45f,.9f,.75f,.9f,.65f};
        v.p[1]=tune[style];v.p[2]=decay[style];v.p[3]=body[style];v.p[4]=snap[style];v.p[5]=noise[style];v.drum.pitchDrop=model==6?.12f:.035f;v.drum.pitchTime=.009f;
        if(model==5){v.p[1]=.42f;v.p[2]=.43f;v.p[3]=.85f;v.p[5]=.8f;}if(model==6)v.drum.fm=.75f;
    }
    if(model>=9&&model<=11){
        static const float tune[6]={.56f,.674f,.824f,.7f,.786f,.59f},decay[6]={.20f,.16f,.10f,.12f,.08f,.17f};
        v.p[1]=tune[style];v.p[2]=model==10?.48f:decay[style];v.p[3]=model==11?.95f:.7f;v.p[5]=model==11?.1f:.25f;v.drum.pitchDrop=0;
    }
    return v;
}
static DrumPreset drumFactoryModel(int model){auto v=drumPreset(kDrumModelStyle[model],model);v.drum.swing=v.drum.humanMs=v.drum.delayMs=0;v.drum.probability=1;v.drum.rolls=1;return v;}

enum EngType { E_MACRO, E_FM, E_HYPER, E_SAMPLER, E_DRONE, E_DRUM, N_ENGINE };
static const char* kEngName[N_ENGINE] = {"MACRO", "FM4", "HYPER", "SAMPLER", "DRONE", "DRUM"};
// what the eight engine parameters mean in each engine (shown on the instrument page)
static const char* kEngParam[N_ENGINE][8] = {
    {"MODEL", "TIMBRE", "COLOUR", "DETUNE", "SUB", "DRIVE", "NOISE", "OCTAVE"},
    {"ALGO", "RATIO 2", "RATIO 3", "RATIO 4", "INDEX 2", "INDEX 3", "INDEX 4", "FEEDBACK"},
    {"CHORD", "DETUNE", "SPREAD", "VOICES", "SHAPE", "PWM", "SUB", "NOISE"},
    {"SAMPLE", "START", "LENGTH", "TUNE", "LOOP", "SLICES", "REVERSE", "DRIVE"},
    {"SAMPLE", "POSITION", "STRETCH", "BLUR", "TONE", "HARMONICS", "SPREAD", "WANDER"},
    {"MODEL","TUNE","DECAY","BODY","SNAP","NOISE","TONE","DRIVE"}};
static const char* kModelName[16] = {"SAW", "PULSE", "FOLD", "SELF FM", "FORMANT", "PLUCK", "BELL", "MORPH", "TRI", "ORGAN", "SYNC", "RING", "WIND", "CRUSH", "PWM", "SAW3"};
constexpr int N_HCH = 28;      // HYPER chord types (up to six notes)
static const char* kChordName[N_HCH] = {"SINGLE", "FIFTH", "SUS2", "MINOR", "MAJOR", "MIN7", "MAJ7", "ADD9", "SUS4", "DIM", "AUG", "MIN6", "MAJ6", "5TH+8VE", "OCTAVES", "FOURTHS", "MIN9", "MAJ9", "DOM7", "DOM9", "MIN11", "6/9", "STACKED 5THS", "SPREAD MAJOR", "SPREAD MINOR", "PENTATONIC", "WHOLE TONE", "QUARTAL"};
static const char* kModSrc[7] = {"OFF", "LFO 1", "LFO 2", "ENV", "HEIGHT", "PATH", "RANDOM"};
static const char* kModDst[7] = {"CUTOFF", "PITCH", "PARAM 1", "PARAM 2", "LEVEL", "PAN", "RESO"};
static const char* kFilterName[3] = {"LOW", "HIGH", "BAND"};

// note lengths used everywhere a time can lock to the tempo: 1/32 .. 1/2 (with triplets T and dotted D), then 1 .. 32 bars; in beats (a quarter note is one beat)
constexpr int N_DIV = 21;
static const float kDivBeats[N_DIV] = {0.08333f, 0.125f, 0.16667f, 0.1875f, 0.25f, 0.33333f, 0.375f, 0.5f, 0.66667f, 0.75f, 1.f, 1.33333f, 1.5f, 2.f, 3.f, 4.f, 8.f, 16.f, 32.f, 64.f, 128.f};
static const char* kDivName[N_DIV] = {"1/32T", "1/32", "1/16T", "1/32D", "1/16", "1/8T", "1/16D", "1/8", "1/4T", "1/8D", "1/4", "1/2T", "1/4D", "1/2", "1/2D", "1 BAR", "2 BARS", "4 BARS", "8 BARS", "16 BARS", "32 BARS"};
constexpr int N_MOD = 2;
struct Mod { uint8_t src = 0, dst = 0; float amt = 0.f, mix = 1.f; };      // amt: sweep depth; mix: how much modulation is applied
constexpr int N_LFO_SHAPES=7;
static const char* kLfoShape[N_LFO_SHAPES]={"SINE","TRIANGLE","RAMP UP","RAMP DOWN","SQUARE","HOLD RANDOM","SMOOTH RANDOM"};
static float lfoRandom(uint64_t cycle,uint32_t seed){uint32_t x=(uint32_t)cycle^(uint32_t)(cycle>>32)^(seed*747796405u+2891336453u);x^=x>>16;x*=2246822519u;x^=x>>13;x*=3266489917u;x^=x>>16;return (x>>8)*(2.f/16777215.f)-1.f;}
static float lfoWave(int shape,float phase,uint64_t cycle=0,uint32_t seed=0){float wraps=ffloor(phase);float p=phase-wraps;if(wraps>0)cycle+=(uint64_t)wraps;switch(shape){case 1:return p<.25f?4*p:p<.75f?2-4*p:4*p-4;case 2:return 2*p-1;case 3:return 1-2*p;case 4:return p<.5f?1.f:-1.f;case 5:return lfoRandom(cycle,seed);case 6:{float t=p*p*(3-2*p);return lfoRandom(cycle,seed)*(1-t)+lfoRandom(cycle+1,seed)*t;}default:return std::sin(6.283185307f*p);}}
struct DelaySettings {
    uint8_t mode=2, tape=0, rightFree=0, rightDiv=9;
    uint16_t rightMs=375;
    float width=1.f, lowCut=0.f, highCut=1.f, modulation=0.f, modRate=.3f, duck=0.f;
};
static const char* kDelayMode[3]={"MONO","STEREO","PING PONG"};
struct FmOperator {
    float ratio = 1.f, fine = 0.f, hz = 440.f, level = 1.f;
    float attack = 0.005f, decay = 0.4f, sustain = 0.65f, release = 0.5f;
    float feedback = 0.f; uint8_t fixed = 0; uint8_t shape = 0;      // shape: the operator's wave (see kFmShape)
};
constexpr int N_FMSHAPE = 12;
static const char* kFmShape[N_FMSHAPE] = {"SIN", "SW2", "SW3", "SW4", "SW5", "SW6", "SAW", "SQU", "PUL", "IMPTRI", "NOISE", "TRI"};
struct FmPatch {
    FmOperator op[4];
    float route[4][4] = {}; // destination, source; signed phase modulation in radians
    float output[4] = {1.f, 0.f, 0.f, 0.f};
    uint8_t custom = 0;
};
struct Instrument {
    uint8_t engine = E_MACRO;
    char name[12] = "NEW";
    float p[8] = {0, .5f, .5f, 0, 0, 0, 0, .5f};
    float cutoff = 1.f, res = 0.1f; uint8_t ftype = 0;           // filter: 0 lowpass 1 highpass 2 bandpass
    float atk = 0.01f, dec = 0.3f, sus = 0.7f, rel = 0.25f;     // 0..1 each, mapped to seconds
    float level = 0.8f, pan = 0.f, revSend = 0.f, dlySend = 0.f, choSend = 0.f;      // revSend and dlySend are how much of this sound goes to its reverb and its delay (the mix)
    uint8_t revType = 1, dlyTime = 3; float revSize = 0.5f, revDecay = 0.5f, dlyFb = 0.4f;      // its reverb (room, hall, plate, space; size; decay) and its delay (time in steps; feedback)
    float lfo1 = 0.3f, lfo2 = 0.5f;                             // rates 0..1
    Mod mod[N_MOD];
    float revLowCut=0.f,revHighCut=1.f,filterEnv=0.f;
    uint8_t lfoShape[2]={0,0};
    FmPatch fm;
    DelaySettings delay;
    uint8_t chord = 0;                                         // extra voices stacked on every note, in the key (see Engine::kChordOff)
    uint8_t preset = 0;                                        // which preset of its engine this sound was set from (0 = none or changed by hand)
    uint8_t tmpl = 0, num = 0, ownF = 255, ownX = 0, ownY = 0;      // for a building's own copy: which sound it was made from, its number, and where it stands
    int8_t hyNote[6] = {0, 99, 99, 99, 99, 99}; uint8_t hyScale = 0, hyKey = 0;      // HYPER (Orca handheld): the six chord notes in semitones (99 = unused), and the scale / key they bend into (0 = chord as written)
    uint8_t used = 0;                                     // 0 = a spare slot (hidden), 1 = a sound that has been added to the project
    char sample[96] = "";                                      // SAMPLER / DRONE: the chosen file, as a path inside the samples folder (without .wav)
    uint8_t arp = 0, arpRate = 4, arpOct = 0, arpGate = 2;     // arpeggiator: pattern (0 = off), note length (an index into kDivBeats), extra octaves, gate (0..3 short..tied)
    uint8_t lfoSync = 3, lfoDiv1 = 10, lfoDiv2 = 13, dlyFree = 0, dlyDiv = 9, velo = 7; uint16_t dlyMs = 250;      // velo: how hard this building plays, 0..7 (30% to 100%)
    DrumPatch drum;
    //      // LFO bit 0/1: locked to the tempo (length in lfoDiv); delay: dlyFree = 0 locks to the tempo (dlyDiv), 1 uses dlyMs
};
static void drumSelectModel(Instrument& in,int model){
    auto v=drumFactoryModel(model);auto keep=in.drum;std::copy(v.p,v.p+8,in.p);in.drum=v.drum;
    in.drum.sampleMix=keep.sampleMix;in.drum.sampleTune=keep.sampleTune;in.drum.sampleStart=keep.sampleStart;in.drum.sampleLength=keep.sampleLength;in.drum.sampleDecay=keep.sampleDecay;
    in.drum.probability=keep.probability;in.drum.swing=keep.swing;in.drum.humanMs=keep.humanMs;in.drum.delayMs=keep.delayMs;in.drum.rolls=keep.rolls;in.drum.rollDiv=keep.rollDiv;in.drum.rollFade=keep.rollFade;in.preset=0;
}

// Every graph edge uses the preceding sample, including feedback: deterministic for any routing cycle.
static void fmRouting(const Instrument& in, float route[4][4], float output[4]) {
    if (in.fm.custom) { std::memcpy(route, in.fm.route, sizeof in.fm.route); std::memcpy(output, in.fm.output, sizeof in.fm.output); return; }
    std::memset(route, 0, sizeof(float) * 16); std::fill(output, output + 4, 0.f);
    float a=in.p[4]*8.f,b=in.p[5]*8.f,c=in.p[6]*8.f; output[0]=1.f;
    switch(std::min(7,int(in.p[0]*8.f))) {
      case 0: route[0][1]=a;route[1][2]=b;route[2][3]=c;break;
      case 1: route[0][1]=a;route[2][3]=c;output[0]=.7f;output[2]=.45f;break;
      case 4: route[0][1]=a;route[1][2]=b;output[0]=.7f;output[3]=.45f;break;
      case 2: route[0][1]=a;route[0][2]=b;route[0][3]=c;break;
      case 3: output[0]=.6f;output[1]=.4f;output[2]=.4f;route[2][3]=c;break;
      case 5: route[1][3]=b;route[2][3]=c;route[0][1]=a;route[0][2]=b*.7f;break;
      case 6: route[1][3]=b;route[0][1]=a;route[0][2]=c;break;
      default: route[0][1]=a;route[1][2]=b;route[2][3]=c;route[0][3]=c*.5f;break;
    }
    route[3][3]=in.p[7]*1.5f;
}
static void fmMakeCustom(Instrument& in) {
    if(in.fm.custom)return;
    fmRouting(in,in.fm.route,in.fm.output);in.fm.custom=1;
}
// turn a preset-style FM sound (ratios and indexes held in the eight knobs) into an operator-by-operator one that sounds the same, so every operator can be edited
static void fmToOperators(Instrument& in) {
    if(in.fm.custom)return; static const float ratios[9]={.5f,1.f,2.f,3.f,4.f,5.f,6.f,7.f,8.f};
    for(int q=0;q<4;q++){float coarse=q==0?1.f:ratios[std::max(0,std::min(8,int(in.p[q]*8.99f)))];in.fm.op[q].ratio*=coarse;}
    fmRouting(in,in.fm.route,in.fm.output);in.fm.custom=1;for(int q=1;q<4;q++)in.p[q]=(1+0.45f)/8.99f;
    in.fm.route[3][3]=0.f; in.fm.op[3].feedback=in.p[7]*1.5f;      // (the feedback knob moves to the operator that carries it)
}
constexpr int N_MACRO = 50;      // macro shapes: 0-15 the originals, 16-49 the newer (M8 / Braids-style) ones
static const char* kMacroName[N_MACRO] = {"SAW", "PULSE", "FOLD", "SELF FM", "FORMANT", "PLUCK", "BELL", "MORPH", "SINE TRIANGLE", "ORGAN", "SAW SYNC", "RING", "WIND", "CRUSH", "PWM", "SUPERSAW",
    "CSAW", "SAW SQUARE", "BUZZ", "SQUARE SUB", "SAW SUB", "SQUARE SYNC", "TRIPLE SAW", "TRIPLE SQUARE", "TRIPLE TRIANGLE", "TRIPLE SINE", "TRIPLE RING", "SAW SWARM", "SAW COMB", "TOY",
    "DIGITAL LP", "DIGITAL PK", "DIGITAL BP", "DIGITAL HP", "VOSIM", "VOWEL", "VOWEL FOF", "HARMONICS", "FM", "FEEDBACK FM", "CHAOTIC FM", "PLUCKED", "BOWED", "BLOWN", "FLUTED",
    "FILTERED NOISE", "TWIN PEAKS", "CLOCKED NOISE", "PARTICLE NOISE", "GRANULAR CLOUD"};
static const int kHCh[N_HCH][6] = {{0, 0, 0, 0, 0, 0}, {0, 7, 12, 0, 0, 0}, {0, 2, 7, 12, 0, 0}, {0, 3, 7, 12, 0, 0}, {0, 4, 7, 12, 0, 0}, {0, 3, 7, 10, 0, 0}, {0, 4, 7, 11, 0, 0}, {0, 4, 7, 14, 0, 0}, {0, 5, 7, 12, 0, 0}, {0, 3, 6, 9, 0, 0}, {0, 4, 8, 12, 0, 0}, {0, 3, 7, 9, 0, 0}, {0, 4, 7, 9, 0, 0}, {0, 7, 12, 19, 0, 0}, {0, 12, 24, 0, 0, 0}, {0, 5, 10, 15, 0, 0},
    {0, 3, 7, 10, 14, 0}, {0, 4, 7, 11, 14, 0}, {0, 4, 7, 10, 0, 0}, {0, 4, 7, 10, 14, 0}, {0, 3, 7, 10, 14, 17}, {0, 4, 7, 9, 14, 0}, {0, 7, 14, 21, 28, 0}, {0, 7, 12, 16, 19, 24}, {0, 7, 12, 15, 19, 24}, {0, 2, 4, 7, 9, 0}, {0, 2, 4, 6, 8, 10}, {0, 5, 10, 15, 20, 25}};
static const int kHChN[N_HCH] = {1, 3, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 3, 4, 5, 5, 4, 5, 6, 5, 5, 6, 6, 5, 6, 6};
// HYPER scales: semitones above the key (a scale of any length); chord intervals in semitones are bent onto the scale's degrees
constexpr int N_HSCALE = 14;
static const char* kHScaleName[N_HSCALE] = {"OFF (AS WRITTEN)", "MAJOR", "MINOR", "DORIAN", "PHRYGIAN", "LYDIAN", "MIXOLYDIAN", "LOCRIAN", "HARMONIC MINOR", "MELODIC MINOR", "MAJOR PENTATONIC", "MINOR PENTATONIC", "WHOLE TONE", "BLUES"};
static const int kHScale[N_HSCALE][8] = {{0}, {0, 2, 4, 5, 7, 9, 11, -1}, {0, 2, 3, 5, 7, 8, 10, -1}, {0, 2, 3, 5, 7, 9, 10, -1}, {0, 1, 3, 5, 7, 8, 10, -1}, {0, 2, 4, 6, 7, 9, 11, -1}, {0, 2, 4, 5, 7, 9, 10, -1}, {0, 1, 3, 5, 6, 8, 10, -1},
    {0, 2, 3, 5, 7, 8, 11, -1}, {0, 2, 3, 5, 7, 9, 11, -1}, {0, 2, 4, 7, 9, -1, -1, -1}, {0, 3, 5, 7, 10, -1, -1, -1}, {0, 2, 4, 6, 8, 10, -1, -1}, {0, 3, 5, 6, 7, 10, -1, -1}};
static int hyScaleLen(int s) { if (s <= 0) return 12; int n = 0; while (n < 8 && kHScale[s][n] >= 0) n++; return n; }
static int hyScalePitch(int s, int k) { int n = hyScaleLen(s); int o = (k >= 0 ? k / n : -((-k + n - 1) / n)); int r = k - o * n; return 12 * o + kHScale[s][r]; }
// the chord of a note that is played: semitone offsets from the note, bent into the scale if there is one
static int hyperChord(const Instrument& in, float midiNote, float* off) {
    int cnt = 0; int s = std::min<int>(N_HSCALE - 1, in.hyScale); int m = (int)std::lround(midiNote);
    if (s == 0) { for (int k = 0; k < 6; k++) if (in.hyNote[k] != 99) off[cnt++] = (float)in.hyNote[k]; return std::max(1, cnt); }
    int n = hyScaleLen(s), rel = m - in.hyKey; int oct = (int)ffloor(rel / 12.0f), pc = rel - 12 * oct, j = 0; for (int i = 0; i < n; i++) if (kHScale[s][i] <= pc) j = i;      // the note's place in the scale (snapped down if it is not in it)
    int base = oct * n + j, rootP = rel;      // every chord note lands on a pitch of the scale (a played note outside the scale is moved down onto it)
    for (int k = 0; k < 6; k++) if (in.hyNote[k] != 99) { int x = in.hyNote[k]; int d = (int)std::lround(x * (float)n / 12.0f); off[cnt++] = (float)(hyScalePitch(s, base + d) - rootP); }
    return std::max(1, cnt);
}
struct Voice {
    bool on = false, rel = false, kill = false;   /* kill: fading out fast to make room (a few ms, no click) */
    int flr = 0, slot = -1, rvu = -1, dlu = -1;      // rvu / dlu: which shared reverb and which delay line carry this note's sends
    Instrument in; float f = 440, vel = 1, fpan = 0, dist = 0, row = 0;
    float t = 0, relT = 0, lenT = 0.2f, envLevel = 0, relStart = 0;
    float ph[16] = {};
    uint64_t lfoCycle[2]={};
    float hyperPhase[18] = {}; float hyMul[6] = {1, 1, 1, 1, 1, 1}; int hyCnt = 0; bool hyInit = false; // Independent state for four chord notes, each with three unison oscillators.
    float fmPrevious[4] = {}, fmEnv[4] = {}, fmEnvStep[4] = {}, fmRelease[4] = {};
    float fmInc[4] = {}, fmRoute[4][4] = {}, fmOutput[4] = {}; bool fmReleased = false; float fmReleaseT = 0.f;
    float pluckLp = 0, fLow2 = 0, fa = 0, fb = 0, fc = 0, fd = 0, fbk = 0, fLow = 0, fBand = 0;      // pluck lowpass, two formant filters, FM feedback, main filter
    float filterState[2][2]={},filterCoeff[4]={},filterStep[4]={},cutNorm=1,filterGoal[4]={},filterCutKey=-1,filterResKey=-1,levelKey=-1,levelGain=0;
    float rnd = 0; float spos = 0; int sample = -1, slice = 0;
    float xph[8] = {}; float xs[16] = {}; float dl[1024] = {};   /* 4 KB: the comb and plucked shapes reach ~23 Hz at 24 kHz (was 2048 on the handheld) */ int dlw = 0; bool xinit = false;      // (the new macro shapes) extra phases, filter states, a delay line for comb and plucked sounds
    float gph[8] = {}; float ginc[8] = {}, gage[8] = {}, glen[8] = {};      // grains of the granular cloud
    DrumState drum;
    uint32_t age = 0; int drone = -1;
    // set once when the note starts
    float A = 0.01f, Dc = 0.3f, Rl = 0.25f, decMul = 1.f, menvMul = 1.f, relMul = 1.f, lfoInc1 = 0, lfoInc2 = 0; bool useL1 = false, useL2 = false; float lr1 = -1.f, lr2 = -1.f;
    // run-time envelope state, and "control rate" values recomputed every 16 samples
    float lenScale = 1.f;      // how much longer or shorter than the standard two steps this note is: it stretches the decay too, so a percussive sound really changes with its length
    float decVal = 1.f, menvVal = 1.f, relEnv = 1.f, envCur = 0, envStep = 0; int ctl = 0;
    float cInc = 0, cp1 = 0.5f, cp2 = 0.5f, pitchMul = 1.f, cPluckK = 0, cBell[4] = {0, 0, 0, 0}, cFmEnv = 1.f, cRate = 1.f, gL = 0, gR = 0, ff = 0, qf = 1.f; bool filtOn = false;
};
static float gSinTab[2049]; static bool gSinReady = false;
static void sinInit() { if (gSinReady) return; for (int i = 0; i < 2049; i++) gSinTab[i] = (float)std::sin(6.283185307179586f * i / 2048.0f); gSinReady = true; }
static CS_INL float fsinCycles(float c) { int k = (int)c; if (c < (float)k) k--; c -= (float)k; float x = c * 2048.f; int i = (int)x; if (i > 2047) i = 2047; float f = x - i; return gSinTab[i] + (gSinTab[i + 1] - gSinTab[i]) * f; }   /* no floorf: slow on the chip */
static CS_INL float sinr(float radians) { return fsinCycles(radians * 0.15915494309f); }
// tiny numbers near zero are very slow on the handhelds' processors; tell this thread to treat them as zero
static CS_INL float polyblep(float t, float dt) { if (t < dt) { t /= dt; return t + t - t * t - 1.f; } if (t > 1.f - dt) { t = (t - 1.f) / dt; return t * t + t + t + 1.f; } return 0.f; }
static CS_INL float sawBL(float ph, float dt) { return 2.f * ph - 1.f - polyblep(ph, dt); }
static CS_INL float sqBL(float ph, float dt, float pw) { float v = ph < pw ? 1.f : -1.f; v += polyblep(ph, dt); float p2 = ph - pw; if (p2 < 0) p2 += 1.f; v -= polyblep(p2, dt); return v; }


static inline float fmWave(int shape, float x, float rnd) {
    float c = x * 0.15915494f; c -= ffloor(c);
    switch (shape) {
        case 0: return fsinCycles(c);
        case 1: case 2: case 3: case 4: case 5: { int n = shape + 1; float sum = 0, norm = 0; for (int k = 1; k <= n; k++) { float q = c * k; sum += fsinCycles(q - ffloor(q)) / (float)k; norm += 1.f / (float)k; } return sum / norm * 1.15f; }
        case 6: return 2.f * c - 1.f;
        case 7: return c < 0.5f ? 1.f : -1.f;
        case 8: return c < 0.25f ? 1.f : -1.f;
        case 9: { float t = 4.f * std::fabs(c - 0.5f) - 1.f; return t + 0.18f * fsinCycles(c * 3.f - ffloor(c * 3.f)) - 0.1f * t * t * t; }
        case 10: return rnd * 2.f - 1.f;
        default: return 4.f * std::fabs(c - 0.5f) - 1.f;
    }
}
// presets from the handheld (Lamina buildPresets), none kept in memory: walks the list and fills only the one asked for.
// returns how many presets the engine has; names[] (optional) gets their names.
static int presetWalk(int wantEng, int wantIdx, Instrument* out, const char** names = nullptr, int maxNames = 0) {
        int count = 0; Instrument* last = nullptr;
        auto M16 = [](int i) { return (i + 0.5f) / 16.f; }; auto HC = [](int i) { return (i + 0.5f) / (float)N_HCH; }; auto MM = [](int i) { return (i + 0.5f) / (float)N_MACRO; };
        auto F8 = [](int i) { return (i + 0.5f) / 8.f; }; auto RT = [](int i) { return (i + 0.45f) / 8.99f; }; (void)M16;
        auto add = [&](int eng, const char* nm, std::initializer_list<float> pv, float cut, float res, int ft, float atk, float dec, float sus, float rel, float lvl, float rv, float dl, float ch, int chord = 0, int msrc = 0, int mdst = 0, float mamt = 0.f) {
            last = nullptr; if (eng != wantEng) return; int myIdx = count++; if (names && myIdx < maxNames) names[myIdx] = nm; if (myIdx != wantIdx || !out) return; Instrument& in = *out; in = Instrument(); last = out; in.engine = (uint8_t)eng; snprintf(in.name, sizeof in.name, "%s", nm); int k = 0; for (float v : pv) if (k < 8) in.p[k++] = v;
            in.cutoff = cut; in.res = res; in.ftype = (uint8_t)ft; in.atk = atk; in.dec = dec; in.sus = sus; in.rel = rel; in.level = lvl; in.revSend = rv; in.dlySend = dl; in.choSend = ch; in.chord = (uint8_t)chord; if(msrc==3&&mdst==0)in.filterEnv=mamt;else if (msrc) in.mod[0] = {(uint8_t)msrc, (uint8_t)mdst, mamt}; };
        // ---- AMBIENT: soft, slow, wide (felt pianos, tape strings, dub chords, huge pads); chorus is off in all of them ----
        auto verb = [&](int type, float size, float decay) { if (!last) return; Instrument& in = *last; in.revType = (uint8_t)type; in.revSize = size; in.revDecay = decay; };
        auto dub = [&](int mode, int div, float fb) { if (!last) return; Instrument& in = *last; in.delay.mode = (uint8_t)mode; in.dlyDiv = (uint8_t)div; in.dlyFree = 0; in.dlyFb = fb; };
        // MACRO ambient   (add args: params, cutoff, res, filter, atk, dec, sus, rel, level, reverb, delay, chorus)
        add(E_MACRO, "WARM DRIFT",  {MM(14), 0.6f, 0.25f, 0.35f, 0.25f, 0.f, 0.f, 0.3f}, 0.42f, 0.1f, 0, 0.78f, 0.6f, 1.f, 0.85f, 0.6f, 0.55f, 0.f, 0.f); verb(3, 0.85f, 0.85f);
        add(E_MACRO, "LOW DRONE",   {MM(0), 0.3f, 0.5f, 0.3f, 0.55f, 0.f, 0.03f, 0.05f}, 0.28f, 0.12f, 0, 0.9f, 0.6f, 1.f, 0.9f, 0.6f, 0.5f, 0.f, 0.f); verb(1, 0.8f, 0.8f);
        add(E_MACRO, "TRIP BASS",   {MM(8), 0.3f, 0.5f, 0.f, 0.6f, 0.12f, 0.f, 0.05f}, 0.3f, 0.12f, 0, 0.01f, 0.5f, 0.7f, 0.35f, 0.7f, 0.05f, 0.f, 0.f);
        add(E_MACRO, "HARMONIUM",   {MM(9), 0.5f, 0.5f, 0.22f, 0.15f, 0.08f, 0.02f, 0.3f}, 0.55f, 0.1f, 0, 0.3f, 0.5f, 1.f, 0.55f, 0.55f, 0.4f, 0.f, 0.f); verb(1, 0.6f, 0.65f);
        add(E_MACRO, "CHOIR AAH",   {MM(4), 0.5f, 0.35f, 0.3f, 0.1f, 0.f, 0.05f, 0.3f}, 0.7f, 0.1f, 0, 0.78f, 0.6f, 1.f, 0.82f, 0.55f, 0.6f, 0.f, 0.f); verb(3, 0.8f, 0.8f);
        add(E_MACRO, "PLUCK DRIP",  {MM(5), 0.5f, 0.5f, 0.2f, 0.f, 0.05f, 0.f, 0.3f}, 0.6f, 0.12f, 0, 0.f, 0.35f, 0.f, 0.5f, 0.6f, 0.4f, 0.45f, 0.f); verb(2, 0.6f, 0.65f); dub(2, 9, 0.5f);
        add(E_MACRO, "SOFT SINE",   {MM(8), 0.5f, 0.5f, 0.05f, 0.f, 0.f, 0.f, 0.3f}, 0.6f, 0.05f, 0, 0.3f, 0.5f, 1.f, 0.6f, 0.7f, 0.45f, 0.1f, 0.f); verb(1, 0.7f, 0.7f);
        add(E_MACRO, "NIGHT SWELL", {MM(1), 0.3f, 0.3f, 0.3f, 0.3f, 0.f, 0.05f, 0.1f}, 0.35f, 0.15f, 0, 0.92f, 0.6f, 1.f, 0.92f, 0.4f, 0.6f, 0.f, 0.f); verb(3, 0.9f, 0.9f);
        // FM ambient
        add(E_FM, "FELT PIANO",  {F8(0), RT(1), RT(2), RT(4), 0.12f, 0.1f, 0.12f, 0.03f}, 0.6f, 0.08f, 0, 0.f, 0.7f, 0.12f, 0.7f, 0.5f, 0.45f, 0.f, 0.f, 0, 3, 0, 0.35f); verb(1, 0.7f, 0.7f);
        add(E_FM, "SOFT KEYS",   {F8(4), RT(2), RT(1), RT(5), 0.16f, 0.1f, 0.15f, 0.f}, 0.62f, 0.08f, 0, 0.f, 0.6f, 0.15f, 0.65f, 0.6f, 0.45f, 0.f, 0.f); verb(1, 0.65f, 0.7f);
        add(E_FM, "MUSIC BOX",   {F8(1), RT(4), RT(5), RT(1), 0.18f, 0.1f, 0.05f, 0.f}, 0.8f, 0.08f, 0, 0.f, 0.55f, 0.f, 0.65f, 0.5f, 0.5f, 0.2f, 0.f); verb(2, 0.7f, 0.75f); dub(2, 9, 0.45f);
        add(E_FM, "DUB RHODES",  {F8(0), RT(1), RT(2), RT(4), 0.22f, 0.18f, 0.3f, 0.08f}, 0.55f, 0.1f, 0, 0.f, 0.6f, 0.25f, 0.6f, 0.6f, 0.4f, 0.5f, 0.f, 0, 3, 0, 0.3f); verb(1, 0.7f, 0.7f); dub(2, 9, 0.6f);
        add(E_FM, "GLASS HARM",  {F8(0), RT(1), RT(3), RT(1), 0.1f, 0.05f, 0.f, 0.f}, 0.85f, 0.08f, 0, 0.55f, 0.6f, 1.f, 0.8f, 0.5f, 0.6f, 0.f, 0.f); verb(3, 0.85f, 0.85f);
        add(E_FM, "SOFT BELL",   {F8(0), RT(4), RT(1), RT(3), 0.22f, 0.1f, 0.08f, 0.f}, 0.8f, 0.08f, 0, 0.f, 0.6f, 0.f, 0.8f, 0.5f, 0.55f, 0.1f, 0.f); verb(3, 0.85f, 0.85f);
        add(E_FM, "SLOW ORGAN",  {F8(3), RT(1), RT(2), RT(3), 0.08f, 0.08f, 0.05f, 0.f}, 0.6f, 0.08f, 0, 0.45f, 0.5f, 1.f, 0.7f, 0.5f, 0.45f, 0.f, 0.f); verb(1, 0.7f, 0.7f);
        // HYPER ambient
        add(E_HYPER, "TAPE STRINGS", {HC(0), 0.45f, 0.9f, 0.8f, 0.1f, 0.3f, 0.f, 0.05f}, 0.5f, 0.1f, 0, 0.72f, 0.6f, 1.f, 0.8f, 0.5f, 0.55f, 0.f, 0.f); verb(1, 0.8f, 0.8f);
        add(E_HYPER, "MASSIVE DUB",  {HC(5), 0.25f, 0.6f, 0.6f, 0.3f, 0.3f, 0.3f, 0.f}, 0.38f, 0.2f, 0, 0.1f, 0.6f, 0.5f, 0.5f, 0.55f, 0.35f, 0.6f, 0.f); verb(1, 0.75f, 0.75f); dub(2, 9, 0.55f);
        add(E_HYPER, "SHIMMER",      {HC(14), 0.3f, 1.f, 1.f, 0.f, 0.f, 0.f, 0.1f}, 0.8f, 0.1f, 0, 0.85f, 0.6f, 1.f, 0.9f, 0.45f, 0.7f, 0.f, 0.f); verb(3, 0.95f, 0.9f);
        add(E_HYPER, "FROZEN LAKE",  {HC(2), 0.35f, 1.f, 1.f, 0.f, 0.f, 0.f, 0.2f}, 0.55f, 0.1f, 0, 0.95f, 0.6f, 1.f, 0.95f, 0.5f, 0.75f, 0.f, 0.f); verb(3, 0.95f, 0.95f);
        add(E_HYPER, "HAZE PAD",     {HC(7), 0.3f, 0.9f, 0.8f, 0.f, 0.2f, 0.1f, 0.15f}, 0.55f, 0.1f, 0, 0.88f, 0.6f, 1.f, 0.9f, 0.5f, 0.65f, 0.f, 0.f); verb(3, 0.9f, 0.9f);
        add(E_HYPER, "MINOR CLOUD",  {HC(3), 0.3f, 0.8f, 0.7f, 0.1f, 0.2f, 0.2f, 0.f}, 0.45f, 0.12f, 0, 0.8f, 0.6f, 1.f, 0.85f, 0.5f, 0.6f, 0.f, 0.f); verb(1, 0.85f, 0.85f);
        add(E_HYPER, "SLOW SUS",     {HC(8), 0.3f, 0.85f, 0.7f, 0.f, 0.f, 0.f, 0.1f}, 0.5f, 0.1f, 0, 0.82f, 0.6f, 1.f, 0.88f, 0.5f, 0.6f, 0.f, 0.f); verb(3, 0.9f, 0.9f);
        add(E_HYPER, "DEEP CHORD",   {HC(5), 0.2f, 0.5f, 0.5f, 0.2f, 0.4f, 0.5f, 0.f}, 0.3f, 0.15f, 0, 0.4f, 0.6f, 0.9f, 0.7f, 0.55f, 0.5f, 0.25f, 0.f); verb(1, 0.8f, 0.8f); dub(2, 12, 0.5f);
        // MACRO: p = model, timbre, colour, detune, sub, drive, noise, octave (0 = down one, 0.3f = normal, 0.55f = up one)
        add(E_MACRO, "WARM SAW",    {MM(0), 0.5f, 0.5f, 0.3f, 0.1f, 0.1f, 0.f, 0.3f}, 0.55f, 0.15f, 0, 0.02f, 0.5f, 0.7f, 0.3f, 0.7f, 0.2f, 0.f, 0.2f);
        add(E_MACRO, "PULSE LEAD",  {MM(1), 0.45f, 0.5f, 0.15f, 0.f, 0.2f, 0.f, 0.3f}, 0.75f, 0.2f, 0, 0.f, 0.3f, 0.6f, 0.2f, 0.7f, 0.25f, 0.2f, 0.f);
        add(E_MACRO, "FAT BASS",    {MM(0), 0.5f, 0.5f, 0.25f, 0.6f, 0.3f, 0.f, 0.f}, 0.35f, 0.25f, 0, 0.f, 0.3f, 0.6f, 0.15f, 0.55f, 0.05f, 0.f, 0.f, 0, 3, 0, 0.35f);
        add(E_MACRO, "SUB BASS",    {MM(8), 0.95f, 0.5f, 0.f, 0.5f, 0.1f, 0.f, 0.f}, 0.3f, 0.1f, 0, 0.005f, 0.4f, 0.8f, 0.2f, 0.65f, 0.f, 0.f, 0.f);
        add(E_MACRO, "ACID",        {MM(0), 0.5f, 0.5f, 0.05f, 0.f, 0.5f, 0.f, 0.3f}, 0.25f, 0.75f, 0, 0.f, 0.18f, 0.05f, 0.15f, 0.6f, 0.15f, 0.25f, 0.f, 0, 3, 0, 0.55f);
        add(E_MACRO, "ORGAN",       {MM(9), 0.4f, 0.5f, 0.05f, 0.f, 0.f, 0.f, 0.3f}, 0.9f, 0.1f, 0, 0.01f, 0.5f, 1.f, 0.1f, 0.6f, 0.2f, 0.f, 0.3f);
        add(E_MACRO, "SYNC LEAD",   {MM(10), 0.5f, 0.5f, 0.1f, 0.f, 0.2f, 0.f, 0.3f}, 0.8f, 0.2f, 0, 0.f, 0.4f, 0.6f, 0.25f, 0.6f, 0.2f, 0.25f, 0.f, 0, 1, 2, 0.35f);
        add(E_MACRO, "PWM PAD",     {MM(14), 0.8f, 0.2f, 0.3f, 0.2f, 0.f, 0.f, 0.3f}, 0.5f, 0.15f, 0, 0.4f, 0.6f, 1.f, 0.6f, 0.55f, 0.45f, 0.f, 0.5f);
        add(E_MACRO, "WIND",        {MM(12), 0.6f, 0.2f, 0.f, 0.f, 0.f, 0.f, 0.3f}, 0.7f, 0.3f, 0, 0.8f, 1.f, 1.f, 1.f, 0.6f, 0.5f, 0.f, 0.3f);
        add(E_MACRO, "RING BELL",   {MM(11), 0.4f, 0.2f, 0.f, 0.f, 0.f, 0.f, 0.3f}, 0.9f, 0.1f, 0, 0.f, 0.6f, 0.f, 0.5f, 0.55f, 0.4f, 0.1f, 0.f);
        add(E_MACRO, "CRUSHED",     {MM(13), 0.4f, 0.6f, 0.f, 0.f, 0.1f, 0.f, 0.3f}, 0.7f, 0.2f, 0, 0.f, 0.3f, 0.5f, 0.15f, 0.55f, 0.1f, 0.f, 0.f);
        add(E_MACRO, "SAW STAB",    {MM(15), 0.5f, 0.5f, 0.1f, 0.f, 0.15f, 0.f, 0.3f}, 0.65f, 0.2f, 0, 0.f, 0.2f, 0.3f, 0.15f, 0.6f, 0.25f, 0.2f, 0.2f);
        add(E_MACRO, "VOICE",       {MM(4), 0.4f, 0.5f, 0.05f, 0.f, 0.f, 0.f, 0.3f}, 0.9f, 0.1f, 0, 0.1f, 0.5f, 0.8f, 0.4f, 0.6f, 0.4f, 0.f, 0.3f, 0, 1, 1, 0.1f);
        // FM: p = algorithm, ratio 2, ratio 3, ratio 4, index 2, index 3, index 4, feedback
        add(E_FM, "E PIANO",   {F8(0), RT(1), RT(2), RT(4), 0.25f, 0.3f, 0.4f, 0.05f}, 0.95f, 0.1f, 0, 0.f, 0.5f, 0.2f, 0.5f, 0.5f, 0.3f, 0.f, 0.15f);
        add(E_FM, "GLASS BELL",{F8(0), RT(3), RT(4), RT(5), 0.5f, 0.3f, 0.2f, 0.f}, 0.95f, 0.1f, 0, 0.f, 0.55f, 0.f, 0.6f, 0.45f, 0.45f, 0.1f, 0.2f);
        add(E_FM, "TINES",     {F8(4), RT(2), RT(1), RT(5), 0.3f, 0.2f, 0.4f, 0.f}, 0.95f, 0.1f, 0, 0.f, 0.4f, 0.1f, 0.4f, 0.5f, 0.35f, 0.f, 0.1f);
        add(E_FM, "BRASS",     {F8(0), RT(1), RT(1), RT(2), 0.35f, 0.3f, 0.3f, 0.2f}, 0.85f, 0.1f, 0, 0.08f, 0.4f, 0.7f, 0.2f, 0.5f, 0.15f, 0.f, 0.f);
        add(E_FM, "MARIMBA",   {F8(1), RT(4), RT(1), RT(2), 0.3f, 0.2f, 0.f, 0.f}, 0.95f, 0.1f, 0, 0.f, 0.3f, 0.f, 0.3f, 0.55f, 0.2f, 0.f, 0.f);
        add(E_FM, "FM BASS",   {F8(0), RT(1), RT(1), RT(1), 0.55f, 0.15f, 0.f, 0.25f}, 0.8f, 0.1f, 0, 0.f, 0.2f, 0.4f, 0.1f, 0.6f, 0.f, 0.f, 0.f);
        add(E_FM, "ORGAN FM",  {F8(3), RT(2), RT(3), RT(4), 0.1f, 0.1f, 0.1f, 0.f}, 0.95f, 0.1f, 0, 0.01f, 0.5f, 1.f, 0.1f, 0.5f, 0.2f, 0.f, 0.3f);
        add(E_FM, "SPACE",     {F8(5), RT(1), RT(3), RT(2), 0.6f, 0.4f, 0.5f, 0.3f}, 0.8f, 0.1f, 0, 0.4f, 0.6f, 0.8f, 0.7f, 0.45f, 0.5f, 0.3f, 0.4f, 0, 1, 2, 0.4f);
        add(E_FM, "METAL",     {F8(7), RT(5), RT(6), RT(7), 0.5f, 0.6f, 0.5f, 0.4f}, 0.9f, 0.1f, 0, 0.f, 0.4f, 0.2f, 0.4f, 0.4f, 0.2f, 0.f, 0.f);
        // HYPER: p = chord, detune, spread, voices, shape, pwm, sub, noise
        add(E_HYPER, "SUPER PAD",  {HC(0), 0.4f, 0.8f, 1.f, 0.f, 0.3f, 0.2f, 0.f}, 0.5f, 0.1f, 0, 0.4f, 0.5f, 1.f, 0.6f, 0.5f, 0.5f, 0.f, 0.5f);
        add(E_HYPER, "MIN7 PAD",   {HC(5), 0.35f, 0.7f, 0.6f, 0.2f, 0.3f, 0.2f, 0.f}, 0.5f, 0.1f, 0, 0.35f, 0.5f, 1.f, 0.6f, 0.5f, 0.5f, 0.f, 0.45f);
        add(E_HYPER, "SUS STRINGS",{HC(8), 0.3f, 0.9f, 0.8f, 0.f, 0.f, 0.f, 0.f}, 0.6f, 0.1f, 0, 0.5f, 0.5f, 1.f, 0.6f, 0.5f, 0.45f, 0.f, 0.5f);
        add(E_HYPER, "LUSH MAJ7",  {HC(6), 0.3f, 0.8f, 0.8f, 0.1f, 0.2f, 0.f, 0.f}, 0.55f, 0.1f, 0, 0.3f, 0.6f, 0.9f, 0.7f, 0.5f, 0.55f, 0.f, 0.5f);
        add(E_HYPER, "OCTAVES",    {HC(14), 0.2f, 0.6f, 0.6f, 0.f, 0.f, 0.f, 0.f}, 0.7f, 0.1f, 0, 0.1f, 0.5f, 1.f, 0.3f, 0.55f, 0.3f, 0.f, 0.3f);
        add(E_HYPER, "POWER",      {HC(1), 0.2f, 0.5f, 0.5f, 0.7f, 0.5f, 0.f, 0.f}, 0.6f, 0.1f, 0, 0.f, 0.3f, 0.8f, 0.2f, 0.55f, 0.15f, 0.f, 0.f);
        add(E_HYPER, "AIR",        {HC(13), 0.4f, 1.f, 1.f, 0.f, 0.f, 0.f, 0.15f}, 0.8f, 0.1f, 0, 0.7f, 0.6f, 1.f, 0.9f, 0.45f, 0.6f, 0.1f, 0.6f);
        add(E_HYPER, "DARK CHORD", {HC(3), 0.3f, 0.6f, 0.5f, 0.3f, 0.5f, 0.4f, 0.f}, 0.3f, 0.2f, 0, 0.3f, 0.6f, 0.8f, 0.5f, 0.55f, 0.35f, 0.f, 0.3f);
        add(E_HYPER, "DIM SWELL",  {HC(9), 0.35f, 0.9f, 0.8f, 0.1f, 0.f, 0.2f, 0.f}, 0.4f, 0.2f, 0, 0.9f, 0.7f, 1.f, 0.9f, 0.5f, 0.55f, 0.f, 0.55f);
        // SAMPLER: p = file, start, length, tune, loop (0.5f loops), slices, reverse, drive
        add(E_SAMPLER, "ONE SHOT",   {0.f, 0.f, 1.f, 0.5f, 0.f, 0.f, 0.f, 0.f}, 1.f, 0.1f, 0, 0.f, 0.5f, 1.f, 0.2f, 0.7f, 0.2f, 0.f, 0.f);
        add(E_SAMPLER, "LOOPER",     {0.f, 0.f, 1.f, 0.5f, 0.5f, 0.f, 0.f, 0.f}, 1.f, 0.1f, 0, 0.01f, 0.5f, 1.f, 0.3f, 0.7f, 0.3f, 0.f, 0.f);
        add(E_SAMPLER, "SLICES 8",   {0.f, 0.f, 1.f, 0.5f, 0.f, 0.47f, 0.f, 0.f}, 1.f, 0.1f, 0, 0.f, 0.5f, 1.f, 0.15f, 0.7f, 0.2f, 0.15f, 0.f);
        add(E_SAMPLER, "REVERSE",    {0.f, 0.f, 1.f, 0.5f, 0.f, 0.f, 1.f, 0.f}, 1.f, 0.1f, 0, 0.1f, 0.5f, 1.f, 0.3f, 0.7f, 0.4f, 0.f, 0.2f);
        add(E_SAMPLER, "LO-FI",      {0.f, 0.f, 1.f, 0.42f, 0.f, 0.f, 0.f, 0.6f}, 0.6f, 0.2f, 0, 0.f, 0.5f, 1.f, 0.2f, 0.7f, 0.2f, 0.f, 0.f);
        // DRONE (ETHA): p = file, position, stretch, blur, tone, harmonics, spread, wander
        add(E_DRONE, "SOFT STRETCH", {0.f, 0.1f, 0.62f, 0.35f, 0.7f, 0.25f, 0.8f, 0.2f}, 1.f, 0.1f, 0, 0.55f, 0.5f, 1.f, 0.7f, 0.9f, 0.55f, 0.f, 0.25f);
        add(E_DRONE, "DEEP HAZE",    {0.f, 0.4f, 0.8f, 0.7f, 0.4f, 0.6f, 1.f, 0.5f}, 0.7f, 0.1f, 0, 0.7f, 0.5f, 1.f, 0.8f, 0.9f, 0.6f, 0.f, 0.3f);
        add(E_DRONE, "SHIMMER",      {0.f, 0.2f, 0.7f, 0.5f, 0.9f, 0.9f, 0.9f, 0.4f}, 1.f, 0.1f, 0, 0.4f, 0.5f, 1.f, 0.6f, 0.85f, 0.5f, 0.f, 0.4f);
        add(E_DRONE, "SLOW WANDER",  {0.f, 0.3f, 0.9f, 0.6f, 0.5f, 0.4f, 0.7f, 1.f}, 0.9f, 0.1f, 0, 0.8f, 0.5f, 1.f, 0.9f, 0.9f, 0.5f, 0.f, 0.3f);
        if (wantEng == E_DRUM) for (int index = 0; index < N_DRUM_FACTORY; index++) { int myIdx = count++; if (names && myIdx < maxNames) names[myIdx] = kDrumFactoryName[index];
            if (myIdx == wantIdx && out) { *out = Instrument(); out->engine = E_DRUM; drumSelectModel(*out, kDrumFactoryModel[index]); } }
            return count;
}

/* soft saturation: straight up to 1, then bends smoothly towards 2 (no hard corner to crackle on) */
static inline float sat2(float x) { float a = x < 0 ? -x : x; if (a <= 1.f) return x; float d = a - 1.f; float y = 1.f + d / (1.f + d); return x < 0 ? -y : y; }
// shared effects: one reverb and one delay; each channel sends to them (REVERB / DELAY rows)
struct CardFx {
    static constexpr int NC = 4, NA = 2;
    int16_t* cb[2][NC] = {}; int cn[2][NC] = {}, ci[2][NC] = {}; float cf[2][NC] = {};
    int16_t* ab[2][NA] = {}; int an[2][NA] = {}, ai[2][NA] = {};
    int16_t* dl = nullptr; int dn = 0, dw = 0;
    float size = 0.6f, damp = 0.35f, dtime = 0.375f, dfb = 0.45f;   /* dtime: seconds */
    uint8_t sync = 0; float dcur = 0.375f;   /* sync: 0 = free (dtime), else a note length (kDivBeats index) at the tempo; dcur glides to the wanted time (no click when it changes) */
    bool ok = false;
    bool init(float sr) {
        static const int cl[NC] = {1116, 1188, 1277, 1356}, al[NA] = {556, 441};
        for (int s = 0; s < 2; s++) {
            for (int k = 0; k < NC; k++) { cn[s][k] = (int)((cl[k] + s * 23) * sr / 44100.f); cb[s][k] = (int16_t*)calloc(cn[s][k], 2); if (!cb[s][k]) return false; }
            for (int k = 0; k < NA; k++) { an[s][k] = (int)((al[k] + s * 23) * sr / 44100.f); ab[s][k] = (int16_t*)calloc(an[s][k], 2); if (!ab[s][k]) return false; }
        }
        dn = (int)(sr * 0.75f); dl = (int16_t*)calloc(dn, 2); if (!dl) return false;
        ok = true; return true;
    }
    /* in: the summed sends (mono into each); out added to L/R */
    inline void process(float rvIn, float dlIn, float sr, float& L, float& R) {
        float fb = 0.7f + size * 0.28f, d = damp;
        for (int s = 0; s < 2; s++) {
            float acc = 0;
            for (int k = 0; k < NC; k++) { int16_t* b = cb[s][k]; int& i = ci[s][k]; float y = b[i] * (1.f / 16384.f); cf[s][k] = y * (1.f - d) + cf[s][k] * d; float w = sat2(rvIn + cf[s][k] * fb); b[i] = (int16_t)(w * 16384.f); if (++i >= cn[s][k]) i = 0; acc += y; }
            for (int k = 0; k < NA; k++) { int16_t* b = ab[s][k]; int& i = ai[s][k]; float bo = b[i] * (1.f / 16384.f); float w = sat2(acc + bo * 0.5f); b[i] = (int16_t)(w * 16384.f); acc = bo - acc; if (++i >= an[s][k]) i = 0; }
            if (s == 0) L += acc * 0.25f; else R += acc * 0.25f;
        }
        dcur += (dtime - dcur) * 0.0004f;   /* ~100 ms glide, like a tape delay's time knob */
        float len = dcur * sr; if (len < 1.f) len = 1.f; if (len > dn - 2) len = (float)(dn - 2);
        int li = (int)len; float fr = len - li; int rp = dw - li; if (rp < 0) rp += dn; int rq = rp - 1; if (rq < 0) rq += dn;
        float y = (dl[rp] * (1.f - fr) + dl[rq] * fr) * (1.f / 16384.f);
        float w = sat2(dlIn + y * dfb); dl[dw] = (int16_t)(w * 16384.f); if (++dw >= dn) dw = 0;
        L += y * 0.7f; R += y * 0.7f;
    }
};

constexpr int NV = 10;          // voices (set by measurement on the chip)
constexpr int NCH = 16;         // one sound per Orca / MIDI channel
struct Synth {
    float sr = 32000.f, isr = 1.f / 32000.f, bpm = 120.f;   /* isr: 1/sr, the chip has no divider (a division costs ~0.5 us) */ uint32_t rng = 12345, ageCtr = 0; float forceHz = 0.f; bool resetPhase = true; int lastVoiceIdx = -1;
    double lfoClk = 0;   /* seconds since play: every note's LFO starts where the running LFO is, so a slow sweep carries across notes (set to 0 on play) */
    Voice voices[NV]; Instrument bank[NCH]; CardFx fx; float rvBus[256] = {}, dlBus[256] = {}; uint8_t vch[NV] = {}, vnote[NV] = {};
    uint32_t rnd() { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
    CS_INL float rndf() { return (rnd() & 0xFFFFFF) / 16777216.f; }
    static float envTime(float v, float lo, float hi) { return lo * std::pow(hi / lo, v); }
    float lfoHz(const Instrument& in, int w) const { if (!(in.lfoSync & (1 << w))) return lfoRate(w ? in.lfo2 : in.lfo1); return bpm / (60.f * kDivBeats[std::max(1,std::min<int>(N_DIV - 1, w ? in.lfoDiv2 : in.lfoDiv1))]); }      // tempo-locked (a length in beats) or free (a rate in Hz)
    static float lfoRate(float v) { return envTime(v, 0.03f, 40.f); }      // an LFO runs from one wave in half a minute to a fast 40 swirls a second
    static float levelCurve(float l) { return 1.3f * std::pow(std::max(0.f, l), 1.6f); }      // a level knob moves the volume over a wide range, not just near the top
    void controlUpdate(Voice& v) {
        const Instrument& in = v.in; float t = v.t, dt = isr;
        if (!v.rel && t >= v.lenT) { v.rel = true; v.relStart = v.envLevel; v.relEnv = 1.f; }
        float envNew;
        if (v.kill) { envNew = v.envCur * 0.55f; if (envNew < 0.0005f) { v.on = false; return; } }   /* about 7 ms to silence */
        else if (!v.rel) { if (t < v.A) { float x = t / v.A; envNew = x * x * (3.f - 2.f * x); } else {      // a smooth S-shaped start, no corner to click on
             v.decVal *= v.decMul; envNew = in.sus + (1.f - in.sus) * v.decVal; if (envNew < 0.0004f) { v.on = false; return; } } v.envLevel = envNew; }      // a note that has faded to nothing stops costing anything
        else { v.relEnv *= v.relMul; envNew = v.relStart * v.relEnv; if (envNew < 0.0005f) { v.on = false; return; } }
        v.envStep = (envNew - v.envCur) * (1.f / 16.f);
        float l1 = 0, l2 = 0;
        v.useL1 = v.useL2 = false;
        for (const Mod& m : in.mod) { v.useL1 |= m.src == 1; v.useL2 |= m.src == 2; }
        if (v.useL1) { v.lr1 = in.lfo1; v.lfoInc1 = lfoHz(in, 0) * 16.f * isr; } if (v.useL2) { v.lr2 = in.lfo2; v.lfoInc2 = lfoHz(in, 1) * 16.f * isr; }
        if (v.useL1) l1 = lfoWave(in.lfoShape[0],(float)v.ph[14],v.lfoCycle[0],(uint32_t)std::max(0,v.slot)*2);
        if (v.useL2) l2 = lfoWave(in.lfoShape[1],(float)v.ph[15],v.lfoCycle[1],(uint32_t)std::max(0,v.slot)*2+1);
        v.menvVal *= v.menvMul;
        float dCut = v.menvVal*in.filterEnv, dPitch = 0, dP1 = 0, dP2 = 0, dLvl = 0, dPan = 0, dRes = 0;
        for (const Mod& m : in.mod) {
            if (!m.src) continue; float sv = m.src == 1 ? l1 : m.src == 2 ? l2 : m.src == 3 ? v.menvVal : m.src == 4 ? 0.f : m.src == 5 ? 0.f : (v.rnd * 2.f - 1.f); float a = sv * m.amt * std::max(0.f,std::min(1.f,m.mix)); float normalized=(m.src==1||m.src==2)?a*.5f:a;
            switch (m.dst) { case 0: dCut += normalized; break; case 1: dPitch += a * 12.f; break; case 2: dP1 += normalized; break; case 3: dP2 += normalized; break; case 4: dLvl += normalized; break; case 5: dPan += a; break; default: dRes += normalized; }
        }
        v.pitchMul = dPitch != 0.f ? std::pow(2.f, dPitch / 12.f) : 1.f; v.cInc = v.f * v.pitchMul * dt;
        v.cp1 = std::max(0.f, std::min(1.f, in.p[1] + dP1)); v.cp2 = std::max(0.f, std::min(1.f, in.p[2] + dP2));
        if(in.engine==E_DRUM){
            float params[8];std::copy(in.p,in.p+8,params);params[2]=v.cp2;v.drum.configure(params,in.drum,sr);int model=drumModel(in.p[0]);
            if(v.drum.tuneKey!=v.cp1||v.drum.tuneModel!=model||v.drum.tuneMode!=in.drum.pitched){v.drum.tuneKey=v.cp1;v.drum.tuneModel=model;v.drum.tuneMode=in.drum.pitched;if(in.drum.pitched)v.drum.pitchFactorCache=std::pow(2.f,(v.cp1-.5f)*2.f);else v.drum.baseHzCache=drumHz(model,v.cp1);}
            v.drum.targetHz=(in.drum.pitched?v.f*v.drum.pitchFactorCache:v.drum.baseHzCache)*v.pitchMul;
        }
        if (in.engine == E_MACRO) {
            int model = std::min(N_MACRO - 1, (int)(in.p[0] * (float)N_MACRO));
            if (model == 5) { float cut = 200.f + 6000.f * v.cp1 * std::exp(-(t / v.lenScale) * (4.f + 20.f * (1.f - v.cp2))); v.cPluckK = 1.f - std::exp(-6.2832f * std::min(cut, sr * 0.4f) * dt); }
            else if (model == 6) for (int q = 0; q < 4; q++) v.cBell[q] = std::exp(-t * (1.5f + q * (1.5f + 4.f * (1.f - v.cp2)))) * (q ? 0.5f : 1.f);
        } else if (in.engine == E_FM) v.cFmEnv = in.sus + (1.f - in.sus) * std::exp(-t / (0.04f + v.Dc * 0.6f));
        if(in.engine == E_FM) {
            static const float ratios[9]={.5f,1.f,2.f,3.f,4.f,5.f,6.f,7.f,8.f};
            fmRouting(in,v.fmRoute,v.fmOutput);
            if(v.rel && !v.fmReleased){for(int q=0;q<4;q++)v.fmRelease[q]=v.fmEnv[q];v.fmReleased=true;v.fmReleaseT=t;}
            for(int q=0;q<4;q++) {
                const FmOperator& op=in.fm.op[q];
                float coarse=q==0?1.f:ratios[std::max(0,std::min(8,int((q==1?v.cp1:q==2?v.cp2:in.p[3])*8.99f)))];
                float hz=(op.fixed?op.hz:v.f*v.pitchMul*coarse*op.ratio)*std::pow(2.f,op.fine/1200.f);
                v.fmInc[q]=std::max(0.f,std::min(sr*.49f,hz))*isr;
                float a=std::max(.0001f,op.attack), d=std::max(.001f,op.decay), r=std::max(.001f,op.release), target;
                if(v.rel)target=v.fmRelease[q]*std::exp(-4.f*std::max(0.f,t-v.fmReleaseT)/r);
                else if(t<a){float x=t/a;target=x*x*(3.f-2.f*x);}
                else target=op.sustain+(1.f-op.sustain)*std::exp(-4.f*(t-a)/d);
                v.fmEnvStep[q]=(target-v.fmEnv[q])/16.f;
                v.fmRoute[q][q]+=op.feedback;
            }
        }
        float cut=std::max(0.f,std::min(1.f,in.cutoff+dCut));v.cutNorm=cut;v.filtOn=true;
        float resonance=std::max(0.f,std::min(1.f,in.res+dRes));
        if(cut==v.filterCutKey&&resonance==v.filterResKey){for(int q=0;q<4;q++){v.filterCoeff[q]=v.filterGoal[q];v.filterStep[q]=0;}}
        else{float hz=std::min(25.f*std::pow(18000.f/25.f,cut),sr*.45f),g=std::tan(3.14159265359f*hz/sr),damping=2.f-1.95f*resonance;
            float a1=1.f/(1.f+g*(g+damping)),target[4]={a1,g*a1,g*g*a1,damping};
            for(int q=0;q<4;q++){v.filterGoal[q]=target[q];v.filterStep[q]=(target[q]-v.filterCoeff[q])/16.f;}v.filterCutKey=cut;v.filterResKey=resonance;}
        float level=std::max(0.f,in.level+dLvl);if(level!=v.levelKey){v.levelKey=level;v.levelGain=levelCurve(level);}
        float lvl = v.levelGain * v.vel * 1.2f, pan = std::max(-1.f, std::min(1.f, in.pan + dPan + v.fpan));
        v.gL = lvl * (pan > 0 ? 1.f - pan : 1.f); v.gR = lvl * (pan < 0 ? 1.f + pan : 1.f);
    }

    // ---- one voice, one sample: returns stereo ----
    // ---- the newer macro shapes (16..49): one sample of the chosen shape. fk = cycles per sample, pf = the main phase (0..1), p1 = timbre, p2 = colour ----
    static float svfBand(float& low, float& band, float in, float f, float q) { low += f * band; float hi = in - low - q * band; band += f * hi; return band; }
    float macroNew(Voice& v, int m, float fk, float pf, float p1, float p2) {
        auto wrap1 = [](float& p) { p -= ffloor(p); };
        auto saw = [&](float ph, float dt) { return sawBL(ph, dt); };
        auto tri = [](float ph) { return 4.f * std::fabs(ph - 0.5f) - 1.f; };
        auto interval = [](float x) { static const int st[8] = {0, 3, 4, 5, 7, 12, 19, 24}; return std::pow(2.f, st[std::min(7, (int)(x * 8.f))] / 12.f); };      // a knob snapped to musical intervals
        float x = 0.f;
        switch (m) {
            case 16: { float nw = 0.05f + p1 * 0.45f, depth = (0.5f - p2) * 2.f; x = saw(pf, fk); if (pf < nw) x *= depth; } break;      // CSAW: a saw with a notch after the edge
            case 17: { float sq = sqBL(pf, fk, 0.1f + 0.8f * p1); float sw = saw(pf, fk); x = sw + (sq - sw) * p2; } break;      // SAW SQUARE
            case 18: { float r = std::min(0.93f, p1 * 0.95f), th = 6.2831853f * pf; float a = r * sinr(th) / (1.f - 2.f * r * sinr(th + 1.5708f) + r * r);      // BUZZ: sine to a bright comb of harmonics, two copies drifting apart
                       float& p2s = v.xph[0]; p2s += fk * (1.f + p2 * 0.02f); wrap1(p2s); float th2 = 6.2831853f * (float)p2s; float b = r * sinr(th2) / (1.f - 2.f * r * sinr(th2 + 1.5708f) + r * r); x = (a + b) * (1.f - r) * 0.9f; } break;
            case 19: case 20: { float main = m == 19 ? sqBL(pf, fk, 0.5f + 0.4f * (p1 - 0.5f) * 2.f * 0.9f) : saw(pf, fk); float& sp = v.xph[0]; bool two = p2 > 0.5f; sp += fk * (two ? 0.25f : 0.5f); wrap1(sp);
                       float sub = m == 19 ? ((float)sp < 0.5f ? 1.f : -1.f) : saw((float)sp, fk * 0.5f); x = main * 0.6f + sub * 0.4f; } break;      // SQUARE SUB / SAW SUB
            case 21: { float& sl = v.xph[0]; if (pf < fk) sl = 0; sl += fk * (1.f + p1 * 7.f); wrap1(sl); float fs = fk * (1.f + p1 * 7.f); float mst = 1.f - 0.3f * pf; float sq = sqBL((float)sl, fs, 0.5f) * mst; float mn = sqBL(pf, fk, 0.5f); x = sq + (mn - sq) * p2 * 0.5f; } break;      // SQUARE SYNC
            case 22: case 23: case 24: case 25: {      // TRIPLE saw / square / triangle / sine: three oscillators on musical intervals
                float& a = v.xph[0]; float& b = v.xph[1]; float r1 = interval(p1), r2 = interval(p2); a += fk * r1; wrap1(a); b += fk * r2; wrap1(b);
                auto osc = [&](float ph, float dt) { return m == 22 ? saw(ph, dt) : m == 23 ? sqBL(ph, dt, 0.5f) : m == 24 ? tri(ph) : fsinCycles(ph); };
                x = (osc(pf, fk) + osc((float)a, fk * r1) + osc((float)b, fk * r2)) * 0.45f; } break;
            case 26: { float& a = v.xph[0]; float& b = v.xph[1]; float r1 = 1.f + p1 * 4.f, r2 = 1.f + p2 * 6.f; a += fk * r1; wrap1(a); b += fk * r2; wrap1(b); x = ftanh(fsinCycles(pf) * fsinCycles((float)a) * fsinCycles((float)b) * 3.2f); } break;      // TRIPLE RING
            case 27: { float spread = p1 * 0.025f; float sum = 0; for (int i = 0; i < 7; i++) { float& p = v.xph[i]; float d = (i - 3) / 3.f * spread; p += fk * (1.f + d); wrap1(p); sum += saw((float)p, fk * (1.f + d)); }
                       float lp = v.xs[0] += (sum - v.xs[0]) * (0.02f + 0.0f); float hpf = p2 * p2 * 0.2f + 0.0005f; v.xs[1] += (sum - v.xs[1]) * hpf; x = (sum - v.xs[1] * std::min(1.f, p2 * 1.2f)) * 0.22f; (void)lp; } break;      // SAW SWARM: seven saws, colour = high-pass
            case 28: { float sw = saw(pf, fk); float D = std::max(2.f, std::min(1016.f, 1.f / std::max(1e-5f, fk * interval(p1)))); float fb = (p2 - 0.5f) * 1.8f;      // SAW COMB
                       float rp = (float)v.dlw - D; if (rp < 0) rp += 1024.f; int i0 = (int)rp; float fr = rp - i0; float dly = v.dl[i0 & 1023] * (1.f - fr) + v.dl[(i0 + 1) & 1023] * fr; float y = sw + fb * dly; v.dl[v.dlw] = std::max(-4.f, std::min(4.f, y)); v.dlw = (v.dlw + 1) & 1023; x = y * (0.6f - 0.25f * std::fabs(fb)); } break;
            case 29: { float& hp = v.xph[0]; hp += fk * (1.f + p1 * 12.f); bool tick = hp >= 1.f; if (tick) { hp -= 1.f; v.xs[0] = saw(pf, fk * 8.f); } int mask = (int)(p2 * 255.f); int q = (int)(v.xs[0] * 127.f); x = (float)(((q ^ mask) & 255) - 128 + 128 - 128) / 127.f; if (mask == 0) x = v.xs[0]; } break;      // TOY: a clocked, glitched converter
            case 30: case 31: case 32: case 33: {      // DIGITAL FILTER: the filtered waveform built directly (resonant sine under a window), cutoff = timbre, colour = saw..square..triangle
                float R = 1.f + p1 * 14.f; float ph = pf; float win = p2 < 0.5f ? (1.f - ph) * (1.f - p2 * 2.f) + 0.5f * (p2 * 2.f) * (ph < 0.5f ? 1.f : 0.f) + 0.f : (ph < 0.5f ? 1.f - 2.f * ph * (p2 - 0.5f) * 2.f : 0.f);
                float res = fsinCycles((float)(ph * R - ffloor(ph * R)));
                if (m == 30) x = res * win * 1.2f; else if (m == 31) x = (res * win + (1.f - ph) * 0.3f) * 1.0f; else if (m == 32) x = res * win * fsinCycles(ph * 0.5f) * 2.f; else x = (res * (1.f - win) + (ph < 0.5f ? 0.4f : -0.4f) * 0.4f) * 1.1f; } break;
            case 34: { float R1 = 1.f + p1 * 12.f, R2 = 1.f + p2 * 12.f; float a = fsinCycles((float)(pf * R1 - ffloor(pf * R1))), b = fsinCycles((float)(pf * R2 - ffloor(pf * R2))); x = (a * a * (1.f - pf) + b * b * (1.f - pf) * 0.8f - 0.5f) * 1.2f; } break;      // VOSIM: two formants of squared sine pulses
            case 35: case 36: {      // VOWEL / VOWEL FOF: three formants (a e i o u by timbre), colour shifts them
                static const float F[5][3] = {{800, 1150, 2900}, {400, 1600, 2700}, {350, 1700, 2700}, {450, 800, 2830}, {325, 700, 2530}}; float vp = p1 * 4.f; int i0 = std::min(3, (int)vp); float fr = vp - i0; float shift = 0.7f + p2 * 0.8f;
                float src = m == 35 ? saw(pf, fk) : (pf < fk ? 1.f / std::max(fk, 0.001f) * 0.2f : 0.f);
                float sum = 0; static const float gain[3] = {1.f, 0.7f, 0.4f}, qv[3] = {0.12f, 0.08f, 0.06f};
                for (int i = 0; i < 3; i++) { float fc = (F[i0][i] * (1.f - fr) + F[i0 + 1][i] * fr) * shift; float f = 2.f * sinr(3.14159f * std::min(0.45f, fc * isr)); sum += svfBand(v.xs[2 * i], v.xs[2 * i + 1], src, f, qv[i] * 8.f) * gain[i]; }
                x = sum * (m == 35 ? 0.9f : 0.55f); } break;
            case 37: { float c = 1.f + p1 * 11.f, w = 0.5f + p2 * 5.f; float sum = 0, norm = 0; int nmax = std::max(1, std::min(12, (int)(0.45f / std::max(fk, 1e-4f)))); for (int n = 1; n <= nmax; n++) { float a = std::exp(-((n - c) / w) * ((n - c) / w)); float q = pf * n; sum += a * fsinCycles(q - ffloor(q)); norm += a; } x = sum / std::max(0.5f, norm) * 0.8f; } break;      // HARMONICS: twelve sine partials around a centre
            case 38: case 39: case 40: {      // FM / FEEDBACK FM / CHAOTIC FEEDBACK FM: two operators
                float& mp = v.xph[0]; float ratio = 0.5f + ffloor(p2 * 12.f) * 0.5f; mp += fk * ratio; wrap1(mp); float I = p1 * 6.f; float th = 6.2831853f * pf;
                if (m == 38) x = sinr(th + I * fsinCycles((float)mp));
                else if (m == 39) { float y = sinr(th + p1 * 2.4f * v.xs[0] + 0.5f * fsinCycles((float)mp) * p1); v.xs[0] = y; x = y; }
                else { float mo = sinr(6.2831853f * (float)mp + 1.4f * v.xs[1] * p1 + 0.5f * v.xs[0]); float c = sinr(th + I * 0.6f * mo + 1.1f * v.xs[0] * p1); v.xs[1] = mo; v.xs[0] = c; x = c * 0.8f; } } break;
            case 41: {      // PLUCKED: a Karplus-Strong string; timbre = brightness, colour = how long it rings
                float D = std::max(3.f, std::min(1016.f, 1.f / std::max(1e-5f, fk))); if (!v.xinit) { v.xinit = true; for (int i = 0; i < 1024; i++) v.dl[i] = rndf() * 2.f - 1.f; v.xs[0] = 0.f; }
                float rp = (float)v.dlw - (D - 0.5f); if (rp < 0) rp += 1024.f; int i0 = (int)rp; float fr = rp - i0; float rd = v.dl[i0 & 1023] * (1.f - fr) + v.dl[(i0 + 1) & 1023] * fr;
                float k = 0.15f + p1 * 0.8f; v.xs[0] += (rd - v.xs[0]) * k; float gfb = 0.985f + p2 * 0.0149f; float y = v.xs[0] * gfb; v.dl[v.dlw] = y; v.dlw = (v.dlw + 1) & 1023; x = y * 3.5f; } break;
            case 42: { float nmax = std::max(1.f, std::min(20.f, 0.45f / std::max(fk, 1e-4f))); float sum = 0; if (v.dl[0] != p1 || v.dl[1] != p2 || v.dl[2] != 42.f) { v.dl[0] = p1; v.dl[1] = p2; v.dl[2] = 42.f; for (int n = 1; n <= 20; n++) v.dl[2 + n] = std::fabs(sinr(3.14159f * n * (0.05f + p2 * 0.45f))) / (float)n * std::pow(0.97f, (float)n * (1.f - p1) * 2.f); }   /* harmonic levels only change with the knobs: kept in the voice */
                for (int n = 1; n <= (int)nmax; n++) { float q = pf * n; q -= (float)(int)q; sum += v.dl[2 + n] * fsinCycles(q); }
                       v.xs[0] += ((rndf() * 2.f - 1.f) - v.xs[0]) * 0.2f; x = sum * 1.3f + v.xs[0] * 0.04f * p1; } break;      // BOWED: a string's harmonics shaped by bow position, plus a little bow noise
            case 43: { float nmax = std::max(1.f, std::min(21.f, 0.45f / std::max(fk, 1e-4f))); float sum = 0; if (v.dl[0] != p1 || v.dl[2] != 43.f) { v.dl[0] = p1; v.dl[2] = 43.f; for (int n = 1; n <= 21; n += 2) v.dl[2 + n] = 1.f / (float)n * std::pow(0.92f, (float)n * (1.f - p1) * 2.f); }
                for (int n = 1; n <= (int)nmax; n += 2) { float q = pf * n; q -= (float)(int)q; sum += fsinCycles(q) * v.dl[2 + n]; }
                       v.xs[0] += ((rndf() * 2.f - 1.f) - v.xs[0]) * 0.3f; x = sum * 1.1f + v.xs[0] * p2 * 0.15f; } break;      // BLOWN: odd harmonics like a reed pipe, colour = breath noise
            case 44: { float th = pf; float vib = 1.f; (void)vib; x = fsinCycles(th) * 0.8f + 0.18f * p1 * fsinCycles(th * 2.f - ffloor(th * 2.f)) + 0.08f * p1 * fsinCycles(th * 3.f - ffloor(th * 3.f));
                       v.xs[0] += ((rndf() * 2.f - 1.f) - v.xs[0]) * 0.15f; v.xs[1] += (v.xs[0] - v.xs[1]) * 0.3f; x += v.xs[1] * p2 * 0.35f * fsinCycles(th); x *= 1.1f; } break;      // FLUTED: a nearly pure tone with a breathy edge
            case 45: { float f = 2.f * sinr(3.14159f * std::min(0.45f, fk * std::pow(2.f, p1 * 5.f - 1.f))); float q = std::max(0.015f, 1.f - p2 * 0.985f); x = svfBand(v.xs[0], v.xs[1], rndf() * 2.f - 1.f, f, q) * (0.6f + 2.4f * (1.f - q)); } break;      // FILTERED NOISE: noise through a pitched resonator
            case 46: { float f1 = 2.f * sinr(3.14159f * std::min(0.45f, fk)), f2 = 2.f * sinr(3.14159f * std::min(0.45f, fk * (1.f + p1 * 5.f))); float q = std::max(0.02f, 1.f - p2 * 0.98f); float n = rndf() * 2.f - 1.f;
                       x = (svfBand(v.xs[0], v.xs[1], n, f1, q) + svfBand(v.xs[2], v.xs[3], n, f2, q)) * (0.25f + (1.f - q)); } break;      // TWIN PEAKS NOISE: two resonant peaks
            case 47: { float& cp = v.xph[0]; cp += fk * std::pow(2.f, p1 * 5.f); if (cp >= 1.f) { cp -= 1.f; v.xs[0] = rndf() * 2.f - 1.f; } v.xs[1] += (v.xs[0] - v.xs[1]) * (1.f - p2 * 0.97f); x = v.xs[1]; } break;      // CLOCKED NOISE: sample-and-hold noise at the pitch
            case 48: { float dens = 0.0005f + p1 * 0.05f; float imp = rndf() < dens ? (rndf() * 2.f - 1.f) * 6.f : 0.f; float f = 2.f * sinr(3.14159f * std::min(0.45f, fk)); float q = std::max(0.02f, 1.f - p2 * 0.98f); x = svfBand(v.xs[0], v.xs[1], imp, f, q) * 3.f; } break;      // PARTICLE NOISE: random clicks ringing a resonator
            default: {      // 49 GRANULAR CLOUD: small sine grains around the pitch
                float dens = 0.0003f + p1 * 0.012f; if (rndf() < dens) for (int g = 0; g < 8; g++) if (v.gage[g] >= v.glen[g]) { v.gage[g] = 0; v.glen[g] = 100.f + rndf() * 400.f; v.ginc[g] = fk * std::pow(2.f, (rndf() * 2.f - 1.f) * p2 * 1.5f); v.gph[g] = 0; break; }
                float sum = 0; for (int g = 0; g < 8; g++) if (v.gage[g] < v.glen[g]) { float u = v.gage[g] / v.glen[g]; float w = 0.5f - 0.5f * std::cos(6.2831853f * u); v.gph[g] += v.ginc[g]; v.gph[g] -= ffloor(v.gph[g]); sum += w * fsinCycles((float)v.gph[g]); v.gage[g] += 1.f; } x = sum * 0.6f; } break;
        }
        return x;
    }
    /* one sample of the voice's engine (no envelope, filter or gain): false when the voice has just ended */
    inline bool engineSample(Voice& v, float& sL, float& sR) {
        const Instrument& in = v.in; float inc = v.cInc, t = v.t; (void)t;
        sL = 0; sR = 0;
        switch (in.engine) {
            case E_DRUM: {
                bool layerRunning=false;
                if(v.drum.env<.00003f&&v.drum.noiseEnv<.00003f&&!layerRunning){v.on=false;return false;}
                float source=v.drum.process(in.p,in.drum,sr,isr),layer=0;
                if(v.drum.choked){v.drum.chokeGain=std::max(0.f,v.drum.chokeGain-1.f/(sr*.004f));if(v.drum.chokeGain==0){v.on=false;return false;}}
                sL=sR=source*v.drum.chokeGain;(void)layer;
            } break;
            case E_MACRO: {
                int model = std::min(N_MACRO - 1, (int)(in.p[0] * (float)N_MACRO)); float det = in.p[3] * 0.012f; int oct = (int)(in.p[7] * 3.99f) - 1; float fo = inc * (oct >= 0 ? (float)(1 << oct) : 0.5f);
                float p1 = v.cp1, p2 = v.cp2, s = 0; int nOsc = (in.p[3] > 0.02f && model < 16) ? 2 : 1;
                for (int k = 0; k < nOsc; k++) {
                    float fk = fo * (k ? 1.f + det : 1.f); float& ph = v.ph[k]; ph += fk; if (ph >= 1) ph -= 1; float x = 0, pf = (float)ph;
                    switch (model) {
                        case 0: x = sawBL(pf, fk); break;
                        case 1: x = sqBL(pf, fk, 0.1f + 0.8f * p1); break;
                        case 2: { float tri = 4.f * std::fabs(pf - 0.5f) - 1.f; x = sinr(tri * (1.f + p1 * 5.f) * 1.5708f); } break;
                        case 3: { float& pm = v.ph[4 + k]; pm += fk * (1.f + ffloor(p2 * 4.f)); if (pm >= 1) pm -= 1; x = sinr(6.2832f * pf + p1 * 6.f * sinr(6.2832f * (float)pm)); } break;
                        case 4: {
                            float src = sawBL(pf, fk); float fc1 = 300.f + 700.f * p1, fc2 = 800.f + 1700.f * p1 + 300.f * p2, dt = isr;
                            float k1 = 2.f * sinr(3.14159f * std::min(0.45f, fc1 * dt)), k2 = 2.f * sinr(3.14159f * std::min(0.45f, fc2 * dt));
                            v.fa += k1 * v.fb; float h1 = src - v.fa - 0.15f * v.fb; v.fb += k1 * h1;
                            v.fc += k2 * v.fd; float h2 = src - v.fc - 0.15f * v.fd; v.fd += k2 * h2;
                            x = (v.fb + v.fd * 0.7f) * 0.9f;
                        } break;
                        case 5: { x = sawBL(pf, fk); v.pluckLp += (x - v.pluckLp) * v.cPluckK; x = v.pluckLp * 1.4f; } break;
                        case 6: { static const float r[4] = {1.f, 2.76f, 5.4f, 8.93f}; x = 0; for (int q = 0; q < 4; q++) { float& pq = v.ph[8 + q]; pq += fk * r[q] * (1.f + (q ? (p1 - 0.5f) * 0.1f * q : 0.f)); if (pq >= 1) pq -= 1; x += sinr(6.2832f * (float)pq) * v.cBell[q]; } x *= 0.5f; } break;
                        case 7: { float tri = 4.f * std::fabs(pf - 0.5f) - 1.f; float m = p1 * 3.f; if (m < 1) x = fsinCycles(pf) + (tri - fsinCycles(pf)) * m; else if (m < 2) x = tri + (sawBL(pf, fk) - tri) * (m - 1); else { float sw = sawBL(pf, fk); x = sw + (sqBL(pf, fk, 0.5f) - sw) * (m - 2); } if (p2 > 0.5f) x = sinr(x * (1.f + (p2 - 0.5f) * 8.f)); } break;
                        case 8: { float tri = 4.f * std::fabs(pf - 0.5f) - 1.f; x = tri + (fsinCycles(pf) - tri) * p1; if (p2 > 0.5f) x = ftanh(x * (1.f + (p2 - 0.5f) * 8.f)); } break;      // TRI: triangle to sine, then a little push
                        case 9: { auto h = [&](int n) { float q = pf * n; return fsinCycles(q - ffloor(q)); }; x = (h(1) + p1 * h(2) + p2 * 0.8f * h(3) + p1 * 0.5f * h(4) + p2 * 0.4f * h(6)) * 0.55f; } break;      // ORGAN: drawbars
                        case 10: { float& sl = v.ph[12 + k]; float mst = (float)ph; if (mst < fk) sl = 0; sl += fk * (1.f + p1 * 7.f); sl -= ffloor(sl); x = sawBL((float)sl, fk * (1.f + p1 * 7.f)) * (1.f - 0.3f * mst); } break;      // SYNC: a saw reset by the main pitch
                        case 11: { float r = 1.f + p1 * 5.f; float q = pf * r; x = fsinCycles(pf) * fsinCycles(q - ffloor(q)) * 1.6f; if (p2 > 0.5f) x += fsinCycles(pf) * (p2 - 0.5f); } break;      // RING: two sines multiplied
                        case 12: { float kk = 0.01f + 0.9f * p1 * p1; v.pluckLp += ((rndf() * 2.f - 1.f) - v.pluckLp) * kk; v.fLow2 += (v.pluckLp - v.fLow2) * (kk * 1.4f); x = v.fLow2 * (2.5f + 6.f * (1.f - p1)); if (p2 > 0.3f) x *= 0.6f + 0.4f * fsinCycles(pf * (1.f + ffloor(p2 * 4.f)) - ffloor(pf * (1.f + ffloor(p2 * 4.f)))); } break;      // WIND: filtered noise, tuned if wanted
                        case 13: { float lv = std::pow(2.f, 2.f + (1.f - p1) * 6.f); x = sawBL(pf, 0.f); x = ffloor(x * lv + 0.5f) / lv; if (p2 > 0.5f) { float hold = 1.f + ffloor((p2 - 0.5f) * 12.f); float qq = ffloor(pf * hold * 8.f) / (hold * 8.f); x = ffloor(sawBL(qq, 0.f) * lv + 0.5f) / lv; } } break;      // CRUSH: a saw quantised to a few steps
                        case 14: { float w = 0.5f + 0.42f * p1 * fsinCycles((float)std::fmod(v.t * (0.3f + p2 * 5.f), 1.0f)); x = sqBL(pf, fk, w); } break;      // PWM: a pulse whose width wobbles
                        case 15: { float& pa = v.ph[4 + k]; float& pb = v.ph[6 + k]; float d3 = 0.002f + p1 * 0.03f; pa += fk * (1.f + d3); if (pa >= 1) pa -= 1; pb += fk * (1.f - d3); if (pb >= 1) pb -= 1; x = (sawBL(pf, fk) + sawBL((float)pa, fk * (1.f + d3)) + sawBL((float)pb, fk * (1.f - d3))) * 0.45f; } break;      // SAW3: three saws pulling apart
                        default: x = macroNew(v, model, fk, pf, p1, p2); break;
                    }
                    s += x;
                }
                s *= (nOsc == 2 ? 0.5f : 1.f);
                if (in.p[4] > 0.01f) { float& sp = v.ph[10]; sp += fo * 0.5f; if (sp >= 1) sp -= 1; s += sinr(6.2832f * (float)sp) * in.p[4] * 0.8f; }
                if (in.p[6] > 0.01f) s += (rndf() * 2.f - 1.f) * in.p[6] * 0.5f;
                if (in.p[5] > 0.01f) s = ftanh(s * (1.f + in.p[5] * 6.f)) * (1.f / (0.6f + in.p[5] * 0.4f));
                sL = sR = s;
            } break;
            case E_FM: {
                /* the four operators are worked out side by side, stage by stage (same maths as one after another):
                   the chip's float unit waits several cycles for each result, and four independent chains fill those waits */
                const float* P = v.fmPrevious; float e[4], pm[4], ph[4], w[4], next[4];
                #pragma GCC unroll 4
                for (int q = 0; q < 4; q++) e[q] = (v.fmEnv[q] += v.fmEnvStep[q]);
                #pragma GCC unroll 4
                for (int q = 0; q < 4; q++) pm[q] = v.fmRoute[q][0] * P[0] + v.fmRoute[q][1] * P[1] + v.fmRoute[q][2] * P[2] + v.fmRoute[q][3] * P[3];
                #pragma GCC unroll 4
                for (int q = 0; q < 4; q++) { float x = v.ph[q] + v.fmInc[q]; x -= ffloor(x); v.ph[q] = x; ph[q] = x; }
                if (!(in.fm.op[0].shape | in.fm.op[1].shape | in.fm.op[2].shape | in.fm.op[3].shape)) {
                    #pragma GCC unroll 4
                    for (int q = 0; q < 4; q++) w[q] = sinr(6.283185307f * ph[q] + pm[q]);
                } else {
                    for (int q = 0; q < 4; q++) w[q] = in.fm.op[q].shape ? fmWave(in.fm.op[q].shape, 6.283185307f * ph[q] + pm[q], rndf()) : sinr(6.283185307f * ph[q] + pm[q]);
                }
                #pragma GCC unroll 4
                for (int q = 0; q < 4; q++) next[q] = w[q] * e[q] * in.fm.op[q].level;
                sL = next[0] * v.fmOutput[0] + next[1] * v.fmOutput[1] + next[2] * v.fmOutput[2] + next[3] * v.fmOutput[3];
                std::memcpy(v.fmPrevious, next, sizeof next); sR = sL;
            } break;
            case E_HYPER: {
                if (!v.hyInit) { v.hyInit = true; float off[6] = {0}; v.hyCnt = hyperChord(in, 69.f + 12.f * std::log2(std::max(1.f, v.f) / 440.f), off); if (v.hyCnt > 4) v.hyCnt = 4; for (int k = 0; k < v.hyCnt; k++) v.hyMul[k] = std::pow(2.f, off[k] / 12.f); }      // the chord is worked out once, when the note starts
                int nv = std::min(2, 1 + (int)(in.p[3] * 2.99f));   /* card: at most 2 detuned copies per chord note (3 on the handheld) */ float det = 0.001f + v.cp1 * 0.012f, spread = v.cp2; float shape = in.p[4], pw = 0.5f + in.p[5] * 0.4f;
                float accL = 0, accR = 0; int cnt = 0;
                for (int c = 0; c < v.hyCnt; c++) {
                    float ci = inc * v.hyMul[c];
                    for (int u = 0; u < nv; u++) {
                        float off = nv == 1 ? 0.f : (u * (nv == 2 ? 1.f : 0.5f) * 2.f - 1.f); float fk = ci * (1.f + off * det); float& ph = v.hyperPhase[c * 3 + u]; ph += fk; if (ph >= 1) ph -= 1;
                        float x = shape < 0.35f ? sawBL((float)ph, fk) : shape > 0.99f ? sqBL((float)ph, fk, pw) : sawBL((float)ph, fk) * (1.f - shape) + sqBL((float)ph, fk, pw) * shape; /* the square is only worked out when it is really wanted */ float pan = off * spread;
                        accL += x * (0.5f - 0.5f * pan); accR += x * (0.5f + 0.5f * pan); cnt++;
                    }
                }
                static const float kInvSqrt[9] = {1.f, 1.f, 0.70710678f, 0.57735027f, 0.5f, 0.44721360f, 0.40824829f, 0.37796447f, 0.35355339f}; float norm = cnt < 9 ? kInvSqrt[std::max(1, cnt)] : 1.f / std::sqrt((float)cnt); accL *= norm * 1.2f; accR *= norm * 1.2f;
                if (in.p[6] > 0.01f) { float& sp = v.ph[11]; sp += inc * 0.5f; if (sp >= 1) sp -= 1; float sb = sinr(6.2832f * (float)sp) * in.p[6] * 0.6f; accL += sb; accR += sb; }
                if (in.p[7] > 0.01f) { float n = (rndf() * 2.f - 1.f) * in.p[7] * 0.3f; accL += n; accR += n; }
                sL = accL; sR = accR;
            } break;
            default: break;
        }
        return true;
    }
    void renderVoice(Voice& v, float& outL, float& outR) {
        if (v.ctl <= 0) { controlUpdate(v); v.ctl = 16; if (!v.on) { outL = outR = 0; return; } }
        v.ctl--; v.envCur += v.envStep; v.t += isr;
        if(v.useL1){v.ph[14]+=v.lfoInc1/16.f;float wraps=ffloor(v.ph[14]);v.ph[14]-=wraps;v.lfoCycle[0]+=(uint64_t)wraps;}if(v.useL2){v.ph[15]+=v.lfoInc2/16.f;float wraps=ffloor(v.ph[15]);v.ph[15]-=wraps;v.lfoCycle[1]+=(uint64_t)wraps;}
        for(int q=0;q<4;q++)v.filterCoeff[q]+=v.filterStep[q];
        const Instrument& in = v.in; float sL, sR;
        if (!engineSample(v, sL, sR)) { outL = outR = 0; return; }
        const bool mono = in.engine != E_HYPER;   /* MACRO, FM4 and DRUM give the same signal on both sides: filter it once */
        if(v.filtOn){float* channels[2]={&sL,&sR};for(int ch=0;ch<(mono?1:2);ch++){float x=*channels[ch],v3=x-v.filterState[ch][1],band=v.filterCoeff[0]*v.filterState[ch][0]+v.filterCoeff[1]*v3,low=v.filterState[ch][1]+v.filterCoeff[1]*v.filterState[ch][0]+v.filterCoeff[2]*v3;
            v.filterState[ch][0]=2*band-v.filterState[ch][0];v.filterState[ch][1]=2*low-v.filterState[ch][1];*channels[ch]=in.ftype==0?low:in.ftype==1?x-v.filterCoeff[3]*band-low:band;}}
        if (mono) sR = sL; outL = sL * v.envCur * v.gL; outR = sR * v.envCur * v.gR;
    }
    /* up to 16 samples of one voice between two control updates (the same sound as renderVoice sample by sample):
       the envelope, filter and gains live in locals, and the engine and filter type are chosen once for the chunk */
    void renderChunk(Voice& v, float* out, float* rvb, float* dlb, int m, float rs, float ds) {
        const Instrument& in = v.in; const bool mono = in.engine != E_HYPER; const int ft = in.ftype; const bool filt = v.filtOn;
        float env = v.envCur, est = v.envStep, t = v.t; const float dt = isr; float gL = v.gL, gR = v.gR;
        float c0 = v.filterCoeff[0], c1 = v.filterCoeff[1], c2 = v.filterCoeff[2], c3 = v.filterCoeff[3];
        const float s0 = v.filterStep[0], s1 = v.filterStep[1], s2 = v.filterStep[2], s3 = v.filterStep[3];
        float a0 = v.filterState[0][0], a1 = v.filterState[0][1], b0 = v.filterState[1][0], b1 = v.filterState[1][1];
        const bool l1 = v.useL1, l2 = v.useL2; const float li1 = v.lfoInc1 / 16.f, li2 = v.lfoInc2 / 16.f;
        int done = 0;
        for (int i = 0; i < m; i++) {
            env += est; t += dt; v.t = t;
            if (l1) { v.ph[14] += li1; float w = ffloor(v.ph[14]); v.ph[14] -= w; v.lfoCycle[0] += (uint64_t)w; }
            if (l2) { v.ph[15] += li2; float w = ffloor(v.ph[15]); v.ph[15] -= w; v.lfoCycle[1] += (uint64_t)w; }
            c0 += s0; c1 += s1; c2 += s2; c3 += s3;
            float sL, sR; done = i + 1;
            if (!engineSample(v, sL, sR)) break;
            if (filt) {
                { float x = sL, v3 = x - a1, band = c0 * a0 + c1 * v3, low = a1 + c1 * a0 + c2 * v3; a0 = 2 * band - a0; a1 = 2 * low - a1; sL = ft == 0 ? low : ft == 1 ? x - c3 * band - low : band; }
                if (!mono) { float x = sR, v3 = x - b1, band = c0 * b0 + c1 * v3, low = b1 + c1 * b0 + c2 * v3; b0 = 2 * band - b0; b1 = 2 * low - b1; sR = ft == 0 ? low : ft == 1 ? x - c3 * band - low : band; }
            }
            if (mono) sR = sL;
            float l = sL * env * gL, r = sR * env * gR;
            out[2 * i] += l; out[2 * i + 1] += r; if (rs > 0) rvb[i] += (l + r) * rs; if (ds > 0) dlb[i] += (l + r) * ds;
        }
        v.ctl -= done; v.envCur = env;
        v.filterCoeff[0] = c0; v.filterCoeff[1] = c1; v.filterCoeff[2] = c2; v.filterCoeff[3] = c3;
        v.filterState[0][0] = a0; v.filterState[0][1] = a1; v.filterState[1][0] = b0; v.filterState[1][1] = b1;
    }
    /* what one voice costs on the chip, microseconds per output sample (measured with synthbench, engine + envelope + filter) */
    static float voiceCost(const Instrument& in) {
        if (in.engine == E_FM) return 3.6f; if (in.engine == E_HYPER) return 5.3f; if (in.engine == E_DRUM) return 3.2f;
        int m = std::min(N_MACRO - 1, (int)(in.p[0] * (float)N_MACRO));
        return m < 16 ? 2.4f : (m == 42 || m == 43) ? 8.f : m >= 44 ? 5.3f : 4.f;
    }
    float budgetUs = 30.f, fxCostUs = 2.7f;   /* a 24 kHz sample lasts 41.7 us; the rest is the audio task's own work and headroom */
    /* before a new note: while the voices already sounding would not leave room for it, fade out the quietest releasing voice, else the oldest */
    void makeRoom(float need) {
        for (int guard = 0; guard < NV; guard++) {
            float load = fxCostUs; for (auto& v : voices) if (v.on && !v.kill) load += voiceCost(v.in);
            if (load + need <= budgetUs) return;
            Voice* vic = nullptr; float quiet = 1e9f;
            for (auto& v : voices) if (v.on && !v.kill && v.rel && v.envCur < quiet) { quiet = v.envCur; vic = &v; }
            if (!vic) { uint32_t oldest = 0xFFFFFFFFu; for (auto& v : voices) if (v.on && !v.kill && v.age < oldest) { oldest = v.age; vic = &v; } }
            if (!vic) return; vic->kill = true; vic->ctl = 0;
        }
    }
    // an Orca / MIDI note: channel ch plays the sound bank[ch]; held until noteOff (Orca sends it when the note length is over)
    void noteOn(int ch, int midi, int vel127) {
        ch &= 15; const Instrument& in = bank[ch]; float velMul = std::max(0.05f, vel127 / 127.f);
        if (in.engine == E_DRUM && in.drum.choke) for (auto& old : voices) if (old.on && old.in.engine == E_DRUM && old.in.drum.choke == in.drum.choke) old.drum.choked = true;
        Voice* vp = nullptr;
        /* voices per channel: HYPER 2 (each is a whole chord), FM4 3, the rest 4. A full channel reuses its own oldest note. */
        { int lim = in.engine == E_HYPER ? 2 : in.engine == E_FM ? 3 : 4, cnt = 0; Voice* old = nullptr;
          for (int i = 0; i < NV; i++) if (voices[i].on && vch[i] == ch) { cnt++; if (!old || voices[i].age < old->age) old = &voices[i]; }
          if (cnt >= lim) vp = old; }
        if (!vp) makeRoom(voiceCost(in));
        if (!vp) for (auto& v : voices) if (!v.on) { vp = &v; break; }
        if (!vp) {
            float quiet = 1e9f; for (auto& v : voices) if (v.rel && v.envCur < quiet) { quiet = v.envCur; vp = &v; }
            if (!vp) { uint32_t oldest = 0xFFFFFFFFu; for (auto& v : voices) if (v.age < oldest) { oldest = v.age; vp = &v; } }
        }
        Voice& v = *vp; int vi = (int)(vp - voices); vch[vi] = (uint8_t)ch; vnote[vi] = (uint8_t)midi;
        v.~Voice(); new (&v) Voice(); v.on = true; v.in = in;   /* reset in place: a 10 KB temporary does not fit the stack */ v.f = 440.f * std::pow(2.f, (midi - 69) / 12.f); v.lenT = 1e9f; v.slot = ch; v.age = ++ageCtr; v.vel = velMul;
        { float s16 = 16.f * isr;
          v.A = envTime(in.atk, 0.005f, 3.f);
          v.lenScale = 1.f; v.Dc = envTime(in.dec, 0.01f, 4.f); v.Rl = envTime(in.rel, 0.02f, 5.f);
          v.decMul = std::exp(-s16 / v.Dc); v.menvMul = std::exp(-s16 / (0.02f + v.Dc * 0.5f)); v.relMul = std::exp(-s16 / v.Rl * 4.f);
          v.lfoInc1 = lfoHz(in, 0) * s16; v.lfoInc2 = lfoHz(in, 1) * s16; v.lr1 = in.lfo1; v.lr2 = in.lfo2;
          for (const Mod& m : in.mod) { if (m.src == 1) v.useL1 = true; if (m.src == 2) v.useL2 = true; } }
        v.rnd = rndf();
        for (int i = 0; i < 14; i++) v.ph[i] = resetPhase ? 0.f : rndf();
        for (int w = 0; w < 2; w++) { double c = lfoClk * lfoHz(in, w); double fl = std::floor(c); v.ph[14 + w] = (float)(c - fl); v.lfoCycle[w] = (uint64_t)fl; }
        if (v.in.engine == E_DRUM) { v.f = v.in.drum.pitched ? v.f : drumHz(drumModel(v.in.p[0]), v.in.p[1]); v.drum.hz = v.drum.targetHz = v.f; v.drum.rng = rnd() | 1; v.drum.configure(v.in.p, v.in.drum, sr); v.in.sus = 1; v.A = .0005f; v.lenT = drumDecay(v.in.p[2]) * 1.5f + .1f; v.sample = -1; }
    }
    void noteOff(int ch, int midi) { for (int i = 0; i < NV; i++) if (voices[i].on && !voices[i].rel && vch[i] == (ch & 15) && vnote[i] == midi && voices[i].in.engine != E_DRUM) voices[i].lenT = voices[i].t; }
    void stealOldest() { Voice* o = nullptr; for (auto& v : voices) if (v.on && !v.kill && (!o || v.age < o->age)) o = &v; if (o) { o->kill = true; o->ctl = 0; } }   /* a fade of a few ms, not a cut */
    void allOff() { for (auto& v : voices) if (v.on) v.lenT = v.t; }
    // n stereo frames, interleaved, added together and clipped softly
    void render(float* out, int n) {
        /* one voice at a time for the whole block: its code and state stay in the chip's small cache. Sends go to two mono buses. */
        for (int i = 0; i < 2 * n; i++) out[i] = 0;
        for (int i = 0; i < n; i++) rvBus[i] = dlBus[i] = 0;
        for (auto& v : voices) { if (!v.on) continue; float rs = v.in.revSend * 0.5f, ds = v.in.dlySend * 0.5f;
            int i = 0;
            while (i < n && v.on) {
                if (v.ctl <= 0) { controlUpdate(v); v.ctl = 16; if (!v.on) break; }
                int m = std::min(n - i, v.ctl);
                renderChunk(v, out + 2 * i, rvBus + i, dlBus + i, m, rs, ds); i += m;
            } }
        if (fx.sync && fx.dn > 0) { float t = kDivBeats[fx.sync] * 60.f / std::max(20.f, bpm); while (t * sr > fx.dn - 2) t *= 0.5f; fx.dtime = t; }   /* too long for the 0.75 s memory: half as long, still on the beat */
        lfoClk += n * (double)isr;
        if (fx.ok) for (int i = 0; i < n; i++) fx.process(rvBus[i], dlBus[i], sr, out[2 * i], out[2 * i + 1]);
    }
    void touch(int ch) { for (int i = 0; i < NV; i++) if (voices[i].on && vch[i] == (ch & 15) && voices[i].in.engine == bank[ch & 15].engine) { float sus = voices[i].in.sus; voices[i].in = bank[ch & 15]; if (voices[i].in.engine == E_DRUM) voices[i].in.sus = sus; } }
    int active() const { int c = 0; for (auto& v : voices) if (v.on) c++; return c; }
};

// ---------- the card's sound settings, one list for the SYNTH page and for Orca's ! operator (knob k = row k) ----------
/* ---------- NC: the card's own 16 sounds (2026-12-05), one per Orca channel 0-F, and the easy page's four knobs ----------
   cold, exact, small sounds: pure sines and clicks, metallic FM, frozen chords, dry glitch percussion */
constexpr int N_NC = 16;
static const char* kNcName[N_NC] = {"SINE POINT", "GLASS FM", "COLD CHORD", "SUB THUMP", "DATA CLICK", "MICRO HAT", "FM BASS", "METAL RING",
                                    "GRAIN PLUCK", "FROST PAD", "TAPE KEYS", "ACID LINE", "NOISE CUT", "FM SNAP", "HALO", "STATIC"};
static void ncSound(int idx, Instrument& in) {
    auto MM = [](int i) { return (i + 0.5f) / (float)N_MACRO; }; auto HC = [](int i) { return (i + 0.5f) / (float)N_HCH; };
    auto F8 = [](int i) { return (i + 0.5f) / 8.f; }; auto RT = [](int i) { return (i + 0.45f) / 8.99f; };   /* RT: 0 .5x 1 1x 2 2x 3 3x 4 4x ... 8 8x */
    auto set = [&](uint8_t eng, std::initializer_list<float> pv, float cut, float res, float atk, float dec, float sus, float rel, float lvl, float rv, float dl) {
        in = Instrument(); in.engine = eng; int k = 0; for (float v : pv) if (k < 8) in.p[k++] = v;
        in.cutoff = cut; in.res = res; in.atk = atk; in.dec = dec; in.sus = sus; in.rel = rel; in.level = lvl; in.revSend = rv; in.dlySend = dl; };
    (void)set;
    auto drum = [&](int model, std::initializer_list<float> pv, float lvl, float rv, float dl) {
        in = Instrument(); in.engine = E_DRUM; drumSelectModel(in, model); in.p[0] = (model + 0.5f) / N_DRUM_MODEL;
        int k = 1; for (float v : pv) if (k < 8) in.p[k++] = v; in.level = lvl; in.revSend = rv; in.dlySend = dl; };
    switch (idx & 15) {
        case 0:  set(E_MACRO, {MM(8), 0.f, 0.5f, 0.f, 0.f, 0.f, 0.f, 0.55f}, 1.f, 0.f, 0.f, 0.22f, 0.f, 0.2f, 0.7f, 0.25f, 0.f); break;                 /* SINE POINT: a bare sine blip, up an octave (Alva Noto) */
        case 1:  set(E_FM, {F8(2), RT(7), RT(3), RT(5), 0.22f, 0.12f, 0.18f, 0.05f}, 0.9f, 0.05f, 0.f, 0.55f, 0.f, 0.55f, 0.42f, 0.35f, 0.15f);             /* GLASS FM: three modulators on one carrier, a detuned top */
                 in.fm.op[3].fine = 31.f; break;
        case 2:  set(E_HYPER, {HC(16), 0.18f, 0.7f, 0.6f, 0.f, 0.f, 0.f, 0.f}, 0.42f, 0.08f, 0.55f, 0.6f, 1.f, 0.8f, 0.5f, 0.5f, 0.f); break;            /* COLD CHORD: min9, dark and slow */
        case 3:  drum(0, {0.25f, 0.35f, 0.5f, 0.1f, 0.f, 0.3f, 0.15f}, 0.8f, 0.f, 0.f); break;                                                     /* SUB THUMP: deep sine kick */
        case 4:  drum(23, {0.7f, 0.04f, 0.2f, 0.9f, 0.4f, 0.8f, 0.4f}, 1.f, 0.f, 0.f); in.drum.bits = 8; break;                                 /* DATA CLICK: a few ms of glitch at 8 bits */
        case 5:  drum(9, {0.8f, 0.12f, 0.2f, 0.8f, 0.9f, 0.8f, 0.5f}, 1.f, 0.05f, 0.f); break;                                                    /* MICRO HAT: very short, bright */
        case 6:  set(E_FM, {F8(0), RT(1), RT(1), RT(2), 0.18f, 0.08f, 0.04f, 0.12f}, 0.35f, 0.1f, 0.f, 0.35f, 0.5f, 0.15f, 0.75f, 0.f, 0.f);             /* FM BASS: one-to-one stack, a little feedback growl */
                 in.filterEnv = 0.35f; break;
        case 7:  set(E_FM, {F8(5), RT(5), RT(8), RT(3), 0.35f, 0.3f, 0.25f, 0.f}, 1.f, 0.f, 0.f, 0.85f, 0.f, 0.8f, 0.36f, 0.45f, 0.2f);                  /* METAL RING: inharmonic bell (Autechre metal) */
                 in.fm.op[1].fine = -17.f; in.fm.op[2].fine = 43.f; break;
        case 8:  set(E_MACRO, {MM(41), 0.55f, 0.4f, 0.f, 0.f, 0.f, 0.f, 0.3f}, 0.75f, 0.05f, 0.f, 0.3f, 0.f, 0.35f, 0.45f, 0.3f, 0.45f); break;         /* GRAIN PLUCK: plucked string into the delay */
        case 9:  set(E_HYPER, {HC(22), 0.35f, 1.f, 1.f, 0.f, 0.f, 0.f, 0.12f}, 0.5f, 0.1f, 0.85f, 0.6f, 1.f, 0.95f, 0.45f, 0.75f, 0.f); break;           /* FROST PAD: stacked fifths, wide, with air */
        case 10: set(E_FM, {F8(0), RT(1), RT(2), RT(4), 0.2f, 0.14f, 0.2f, 0.04f}, 0.55f, 0.08f, 0.f, 0.6f, 0.2f, 0.6f, 0.45f, 0.35f, 0.35f);           /* TAPE KEYS: soft electric piano with a slow pitch wobble (Aphex) */
                 in.mod[0] = {1, 1, 0.04f}; in.lfo1 = 0.15f; break;
        case 11: set(E_MACRO, {MM(0), 0.5f, 0.5f, 0.03f, 0.f, 0.55f, 0.f, 0.3f}, 0.22f, 0.78f, 0.f, 0.16f, 0.05f, 0.12f, 0.42f, 0.1f, 0.2f);              /* ACID LINE: saw, high resonance, snappy filter */
                 in.filterEnv = 0.6f; break;
        case 12: drum(19, {0.6f, 0.08f, 0.1f, 0.3f, 1.f, 0.6f, 0.6f}, 1.f, 0.1f, 0.f); break;                                                    /* NOISE CUT: a clipped noise burst */
        case 13: drum(6, {0.5f, 0.15f, 0.6f, 0.8f, 0.4f, 0.6f, 0.4f}, 1.f, 0.15f, 0.f); break;                                                   /* FM SNAP: FM snare, tight */
        case 14: set(E_HYPER, {HC(14), 0.12f, 1.f, 0.8f, 0.f, 0.f, 0.f, 0.f}, 0.8f, 0.05f, 0.4f, 0.6f, 1.f, 0.9f, 0.36f, 0.8f, 0.25f); break;           /* HALO: octaves, sine-like, long tail */
        default: set(E_MACRO, {MM(47), 0.5f, 0.6f, 0.f, 0.f, 0.3f, 0.5f, 0.3f}, 0.7f, 0.2f, 0.01f, 0.4f, 0.6f, 0.3f, 0.3f, 0.3f, 0.f); break;            /* STATIC: clocked noise, pitched hiss */
    }
    snprintf(in.name, sizeof in.name, "%.11s", kNcName[idx & 15]); in.preset = 0;
}
/* the easy page: four knobs over the chosen sound; 0.5 = the sound as made. TONE brightness, SHAPE its character, SPACE reverb and delay, LENGTH how long it rings */
struct Easy { uint8_t sound = 255; float k[4] = {0.5f, 0.5f, 0.5f, 0.5f}; };   /* sound 255 = changed on the full page (the knobs rest) */
static const char* kEasyName[4] = {"TONE", "SHAPE", "SPACE", "LENGTH"};
static inline float easyScale(float base, float x) { x = x < 0 ? 0 : x > 1 ? 1 : x; return x < 0.5f ? base * 2.f * x : base + (1.f - base) * (2.f * x - 1.f); }   /* 0 = none, 0.5 = as made, 1 = full */
static inline float easyAdd(float base, float x, float range) { float v = base + (x - 0.5f) * range; return v < 0 ? 0 : v > 1 ? 1 : v; }
/* every sound the easy page can pick: the card's own 16 (0-15), then the presets of MACRO, FM4, HYPER and DRUM, in that order */
static const uint8_t kListEng[4] = {E_MACRO, E_FM, E_HYPER, E_DRUM};
static int presetCount(int li) { static int n[4] = {-1, -1, -1, -1}; if (n[li] < 0) n[li] = presetWalk(kListEng[li], -1, nullptr); return n[li]; }
static int soundCount() { return N_NC + presetCount(0) + presetCount(1) + presetCount(2) + presetCount(3); }
static bool soundPreset(int idx, int& li, int& k) { k = idx - N_NC; if (k < 0) return false; for (li = 0; li < 4; li++) { if (k < presetCount(li)) return true; k -= presetCount(li); } return false; }
/* level trims for the older presets, measured with synthlab/alltest (a phrase, peak brought to 0.85 at most): the loud ones were driving the card's output into its ceiling */
static const float kPresetTrim[] = {1.000f,1.000f,0.679f,0.621f,1.000f,0.735f,0.635f,1.000f,0.603f,0.532f,0.876f,0.713f,0.729f,0.933f,0.693f,0.760f,0.887f,0.621f,0.866f,0.846f,0.562f,0.815f,0.794f,0.915f,0.735f,0.815f,0.837f,0.767f,0.927f,0.972f,1.000f,1.000f,1.000f,1.000f,0.915f,0.945f,1.000f,1.000f,1.000f,1.000f,1.000f,1.000f,1.000f,1.000f,1.000f,1.000f,0.979f,1.000f,0.832f,0.909f,1.000f,1.000f,1.000f,1.000f,0.767f,1.000f,0.856f,0.837f,0.927f,0.952f,1.000f,1.000f,0.892f,1.000f,1.000f,1.000f,0.668f,1.000f,1.000f,1.000f};
static void presetTrim(uint8_t eng, int k, Instrument& in) { int off = 0; for (int li = 0; li < 4; li++) { if (kListEng[li] == eng) { int g = off + k; if (k >= 0 && g < (int)(sizeof kPresetTrim / sizeof *kPresetTrim)) in.level *= kPresetTrim[g]; return; } off += presetCount(li); } }
static void soundLoad(int idx, Instrument& in) {
    int li, k; if (idx < N_NC) { ncSound(idx, in); return; }
    if (!soundPreset(idx, li, k)) return; uint8_t e = kListEng[li]; presetWalk(e, k, &in); in.engine = e; in.preset = (uint8_t)(k + 1); presetTrim(e, k, in);
}
static uint8_t soundEngine(int idx) { if (idx < N_NC) { static int8_t ce[N_NC]; static bool done = false; if (!done) { Instrument t; for (int i = 0; i < N_NC; i++) { ncSound(i, t); ce[i] = (int8_t)t.engine; } done = true; } return (uint8_t)ce[idx]; }
    int li, k; return soundPreset(idx, li, k) ? kListEng[li] : (uint8_t)E_MACRO; }
static const char* soundName(int idx) { if (idx < N_NC) return kNcName[idx]; int li, k; if (!soundPreset(idx, li, k)) return "?";
    static const char* nm[4][64]; static bool done[4] = {}; if (!done[li]) { presetWalk(kListEng[li], -1, nullptr, nm[li], 64); done[li] = true; } return k < 64 ? nm[li][k] : "?"; }
/* the next / previous sound of one engine (wraps), or its first when from is not one of them */
static int soundStep(uint8_t eng, int from, int dir) {
    int n = soundCount(), cnt = 0; for (int i = 0; i < n; i++) if (soundEngine(i) == eng) cnt++; if (!cnt) return from;
    if (from < 0 || from >= n || soundEngine(from) != eng) { for (int i = 0; i < n; i++) if (soundEngine(i) == eng) return i; }
    int i = from; do { i = (i + dir + n) % n; } while (soundEngine(i) != eng); return i;
}
static void easyApply(const Easy& e, Instrument& in, bool keepLfo = false) {   /* keepLfo: a knob moved, so the LFO rows set by hand stay as they are */
    if (e.sound >= soundCount()) return;
    Mod km[N_MOD]; std::copy(in.mod, in.mod + N_MOD, km); float k1 = in.lfo1, k2 = in.lfo2; uint8_t ks = in.lfoSync, kd1 = in.lfoDiv1, kd2 = in.lfoDiv2, kw0 = in.lfoShape[0], kw1 = in.lfoShape[1];
    soundLoad(e.sound, in);
    if (keepLfo) { std::copy(km, km + N_MOD, in.mod); in.lfo1 = k1; in.lfo2 = k2; in.lfoSync = ks; in.lfoDiv1 = kd1; in.lfoDiv2 = kd2; in.lfoShape[0] = kw0; in.lfoShape[1] = kw1; } const Instrument b = in; const float t = e.k[0], sh = e.k[1], sp = e.k[2], ln = e.k[3];
    in.cutoff = easyAdd(b.cutoff, t, 0.8f);
    if (in.engine == E_FM) { float m = t < 0.5f ? 0.25f + 1.5f * t : 1.f + 0.6f * (t - 0.5f); for (int q = 4; q <= 6; q++) in.p[q] = std::min(1.f, b.p[q] * m); in.p[7] = easyAdd(b.p[7], sh, 0.6f); in.p[4] = std::min(1.f, in.p[4] * (0.5f + sh)); }
    else if (in.engine == E_MACRO) { in.p[1] = easyAdd(b.p[1], sh, 1.f); in.p[2] = easyAdd(b.p[2], sh, 0.6f); }
    else if (in.engine == E_HYPER) { in.p[1] = easyAdd(b.p[1], sh, 0.6f); in.p[4] = easyAdd(b.p[4], sh, 1.f); }
    else if (in.engine == E_DRUM) { in.p[6] = easyAdd(b.p[6], t, 1.f); in.p[3] = easyAdd(b.p[3], sh, 1.f); in.p[7] = easyAdd(b.p[7], sh, 0.6f); in.p[2] = easyScale(b.p[2], ln); }
    in.revSend = easyScale(b.revSend, sp); in.dlySend = easyScale(b.dlySend, sp);
    if (in.engine != E_DRUM) { in.dec = easyScale(b.dec, ln); in.rel = easyScale(b.rel, ln); }
}
constexpr int N_ROWS = 36;   /* 34-35: the card-wide key lock (KEY, SCALE; SCALE OFF = notes pass as written) */   /* 25-32: the two LFOs (where to, how much, how fast, wave), 33: delay locked to the tempo */
static const uint8_t kEngPick[4] = {E_MACRO, E_FM, E_HYPER, E_DRUM};
static int engPickOf(uint8_t e) { for (int i = 0; i < 4; i++) if (kEngPick[i] == e) return i; return 0; }
static const char* rowName(const Instrument& in, int r) {
    static const char* fixedNames[] = {"ENGINE", "", "", "", "", "", "", "", "", "CUTOFF", "RESONANCE", "FILTER", "ATTACK", "DECAY", "SUSTAIN", "RELEASE", "LEVEL", "PAN", "FILTER ENV", "REVERB", "DELAY", "ROOM (ALL)", "DELAY TIME (ALL)", "FEEDBACK (ALL)", "PRESET",
        "LFO 1 TO", "LFO 1 DEPTH", "LFO 1 RATE", "LFO 1 WAVE", "LFO 2 TO", "LFO 2 DEPTH", "LFO 2 RATE", "LFO 2 WAVE", "DELAY SYNC (ALL)", "KEY (ALL)", "SCALE (ALL)"};
    if (r >= 1 && r <= 8) return kEngParam[in.engine][r - 1];
    return fixedNames[r];
}
static CardFx* gFx = nullptr;   /* the shared effects (rows 21-23 and 33 belong to all channels) */
/* LFO rate list, slow to fast: 20 note lengths at the tempo (32 BARS .. 1/32), then 12 free speeds 0.03 .. 40 Hz */
constexpr int N_LRATE = 32, N_LTO = 8, N_DSYNC = 14;
/* key lock: every note on a non-drum channel is moved to the nearest note of the scale (ties go down) before it plays or leaves over USB */
constexpr int N_SCALE = 11;   /* 0 = OFF */
static const char* kScaleName[N_SCALE] = {"OFF", "MAJOR", "MINOR", "DORIAN", "PHRYGIAN", "LYDIAN", "MIXOLYDIAN", "MAJ PENTA", "MIN PENTA", "HARM MINOR", "WHOLE TONE"};
static const char* kScaleShort[N_SCALE] = {"", "MAJ", "MIN", "DOR", "PHR", "LYD", "MIX", "MAJP", "MINP", "HMIN", "WHOL"};
static const uint16_t kScaleMask[N_SCALE] = {0xFFF, 0xAB5, 0x5AD, 0x6AD, 0x5AB, 0xAD5, 0x6B5, 0x295, 0x4A9, 0x9AD, 0x555};   /* bit k = semitone k above the key */
static const char* kKeyName[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
static uint8_t gLockKey = 9, gLockScale = 0;   /* A, off */
static int lockNote(int n) {
    if (!gLockScale || gLockScale >= N_SCALE) return n; uint16_t m = kScaleMask[gLockScale];
    for (int d = 0; d < 12; d++) { int lo = n - d, hi = n + d; if (lo >= 0 && (m >> (((lo - gLockKey) % 12 + 12) % 12) & 1)) return lo; if (hi <= 127 && (m >> (((hi - gLockKey) % 12 + 12) % 12) & 1)) return hi; }
    return n;
}
static int lfoRateIdx(const Instrument& in, int w) { if (in.lfoSync & (1 << w)) { int d = std::max(1, std::min(N_DIV - 1, (int)(w ? in.lfoDiv2 : in.lfoDiv1))); return N_DIV - 1 - d; } return 20 + std::min(11, std::max(0, (int)lroundf((w ? in.lfo2 : in.lfo1) * 11.f))); }
static void lfoRateSet(Instrument& in, int w, int i) { i = std::max(0, std::min(N_LRATE - 1, i)); if (i < 20) { in.lfoSync |= (1 << w); (w ? in.lfoDiv2 : in.lfoDiv1) = (uint8_t)(N_DIV - 1 - i); } else { in.lfoSync &= ~(1 << w); (w ? in.lfo2 : in.lfo1) = (i - 20) / 11.f; } }
static int lfoToIdx(const Instrument& in, int w) { const Mod& m = in.mod[w]; return m.src == w + 1 ? 1 + std::min<int>(6, m.dst) : 0; }
static inline int listIdx(float v, int n) { int k = (int)lroundf(v * (n - 1)); return k < 0 ? 0 : k >= n ? n - 1 : k; }
static int listSize(int r) { return (r == 25 || r == 29) ? N_LTO : (r == 27 || r == 31) ? N_LRATE : (r == 28 || r == 32) ? N_LFO_SHAPES : r == 33 ? N_DSYNC : r == 34 ? 12 : r == 35 ? N_SCALE : 0; }
static float rowGet(const Instrument& in, int r) {
    switch (r) {
        case 0: return engPickOf(in.engine) / 3.f;
        case 9: return in.cutoff; case 10: return in.res; case 11: return in.ftype / 2.f;
        case 12: return in.atk; case 13: return in.dec; case 14: return in.sus; case 15: return in.rel;
        case 16: return in.level; case 17: return (in.pan + 1.f) * 0.5f; case 18: return in.filterEnv;
        case 19: return in.revSend; case 20: return in.dlySend;
        case 24: { int n = presetWalk(in.engine, -1, nullptr); return n > 1 && in.preset ? (in.preset - 1) / (float)(n - 1) : 0; }
        case 21: return gFx ? gFx->size : 0; case 22: return gFx ? (gFx->dtime - 0.02f) / 0.73f : 0; case 23: return gFx ? gFx->dfb / 0.95f : 0;
        case 25: case 29: return lfoToIdx(in, r == 29) / (float)(N_LTO - 1);
        case 26: case 30: { const Mod& m = in.mod[r == 30]; return m.src == (r == 30 ? 2 : 1) ? std::sqrt(std::max(0.f, m.amt)) : 0.f; }
        case 27: case 31: return lfoRateIdx(in, r == 31) / (float)(N_LRATE - 1);
        case 28: case 32: return in.lfoShape[r == 32] / (float)(N_LFO_SHAPES - 1);
        case 33: return gFx ? gFx->sync / (float)(N_DSYNC - 1) : 0;
        case 34: return gLockKey / 11.f; case 35: return gLockScale / (float)(N_SCALE - 1);
        default: return in.p[r - 1];
    }
}
static inline float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static void rowSet(Instrument& in, int r, float v) {
    v = clamp01(v);
    switch (r) {
        case 0: { uint8_t e = kEngPick[(int)(v * 3.f + 0.5f)]; if (e != in.engine) { in = Instrument(); in.engine = e; if (e == E_DRUM) drumSelectModel(in, 0); } } break;
        case 1: if (in.engine == E_DRUM) { int m = std::min(N_DRUM_MODEL - 1, (int)(v * N_DRUM_MODEL)); if (m != drumModel(in.p[0])) { drumSelectModel(in, m); } in.p[0] = (m + 0.5f) / N_DRUM_MODEL; } else in.p[0] = v; break;
        case 9: in.cutoff = v; break; case 10: in.res = v; break; case 11: in.ftype = (uint8_t)(v * 2.f + 0.5f); break;
        case 12: in.atk = v; break; case 13: in.dec = v; break; case 14: in.sus = v; break; case 15: in.rel = v; break;
        case 16: in.level = v; break; case 17: in.pan = v * 2.f - 1.f; break; case 18: in.filterEnv = v; break;
        case 19: in.revSend = v; break; case 20: in.dlySend = v; break;
        case 24: { int n = presetWalk(in.engine, -1, nullptr); if (n < 1) break; int k = std::min(n - 1, (int)(v * (n - 1) + 0.5f)); uint8_t e = in.engine; presetWalk(e, k, &in); in.engine = e; in.preset = (uint8_t)(k + 1); presetTrim(e, k, in); } break;
        case 21: if (gFx) gFx->size = v; break; case 22: if (gFx) { gFx->dtime = 0.02f + v * 0.73f; gFx->sync = 0; } break; case 23: if (gFx) gFx->dfb = v * 0.95f; break;
        case 25: case 29: { int w = r == 29, k = listIdx(v, N_LTO); Mod& m = in.mod[w]; if (!k) { if (m.src == w + 1) m.src = 0; } else { if (m.src != w + 1) { m.amt = 0.f; m.mix = 1.f; } m.src = (uint8_t)(w + 1); m.dst = (uint8_t)(k - 1); } } break;
        case 26: case 30: { int w = r == 30; Mod& m = in.mod[w]; if (m.src == w + 1) m.amt = v * v; } break;   /* squared: fine control over small depths */
        case 27: case 31: lfoRateSet(in, r == 31, listIdx(v, N_LRATE)); break;
        case 28: case 32: in.lfoShape[r == 32] = (uint8_t)listIdx(v, N_LFO_SHAPES); break;
        case 33: if (gFx) gFx->sync = (uint8_t)listIdx(v, N_DSYNC); break;   /* 0 off, 1..13 = 1/32 .. 1/2 */
        case 34: gLockKey = (uint8_t)listIdx(v, 12); break; case 35: gLockScale = (uint8_t)listIdx(v, N_SCALE); break;
        default: in.p[r - 1] = v;
    }
}
// how a row's value reads on screen
static void rowText(const Instrument& in, int r, char* out, int n) {
    float v = rowGet(in, r);
    if (r == 0) { snprintf(out, n, "%s", kEngName[in.engine]); return; }
    if (r == 1) {
        if (in.engine == E_MACRO) { snprintf(out, n, "%s", kMacroName[std::min(N_MACRO - 1, (int)(v * N_MACRO))]); return; }
        if (in.engine == E_DRUM) { snprintf(out, n, "%s", kDrumModel[drumModel(v)]); return; }
        if (in.engine == E_HYPER) { snprintf(out, n, "%s", kChordName[std::min(N_HCH - 1, (int)(v * N_HCH))]); return; }
        snprintf(out, n, "ALGO %d", std::min(7, (int)(v * 8.f)) + 1); return;
    }
    if (r == 11) { snprintf(out, n, "%s", kFilterName[in.ftype % 3]); return; }
    if (r == 17) { snprintf(out, n, "%+d", (int)lroundf(in.pan * 100)); return; }
    if (r == 24) { static const char* nm[64]; int n = presetWalk(in.engine, -1, nullptr, nm, 64); if (!in.preset || in.preset > n) snprintf(out, n > 0 ? 32 : 32, "%s", "(own)"); else snprintf(out, 32, "%s", nm[in.preset - 1]); return; }
    if (r == 22 && gFx) { snprintf(out, n, gFx->sync ? "%d ms (sync)" : "%d ms", (int)lroundf(gFx->dtime * 1000)); return; }
    if (r == 25 || r == 29) { int k = lfoToIdx(in, r == 29); const Mod& m = in.mod[r == 29];
        if (!k) { snprintf(out, n, "%s", m.src ? "OFF (slot used)" : "OFF"); return; }
        int d = k - 1; snprintf(out, n, "%s", d == 2 ? kEngParam[in.engine][1] : d == 3 ? kEngParam[in.engine][2] : kModDst[d]); return; }
    if (r == 27 || r == 31) { int i = lfoRateIdx(in, r == 31); if (i < 20) snprintf(out, n, "%s", kDivName[N_DIV - 1 - i]); else snprintf(out, n, "%.2f HZ", 0.03f * std::pow(40.f / 0.03f, (i - 20) / 11.f)); return; }
    if (r == 28 || r == 32) { snprintf(out, n, "%s", kLfoShape[in.lfoShape[r == 32] % N_LFO_SHAPES]); return; }
    if (r == 33) { int k = gFx ? gFx->sync : 0; snprintf(out, n, "%s", k ? kDivName[k] : "OFF"); return; }
    if (r == 34) { snprintf(out, n, "%s", kKeyName[gLockKey % 12]); return; }
    if (r == 35) { snprintf(out, n, "%s", kScaleName[gLockScale % N_SCALE]); return; }
    snprintf(out, n, "%d", (int)lroundf(v * 100));
}
// a row as Orca writes it: 0..z (36 steps)
static char rowGlyph(const Instrument& in, int r) { int k = (int)lroundf(rowGet(in, r) * 35.f); return "0123456789abcdefghijklmnopqrstuvwxyz"[k < 0 ? 0 : k > 35 ? 35 : k]; }
}  // namespace cs

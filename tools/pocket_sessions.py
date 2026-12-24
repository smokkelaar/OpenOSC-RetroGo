"""Generate the six original Pocket Sessions arrangements and a standalone RG7 album."""
import sys,struct,json,wave
from pathlib import Path
import numpy as np
from scipy import signal
out=Path(sys.argv[1])
out.mkdir(parents=True,exist_ok=True)
R=49152
rate=16384
rng=np.random.default_rng(8149)
pi=np.pi
sin=lambda x:np.sin(2*pi*x)
def noise(n,lo,hi):
    return signal.sosfilt(signal.butter(2,[lo,hi],fs=R,btype='bandpass',output='sos'),rng.normal(size=n))
def tone(instr,midi,d):
    f=440*2**((midi-69)/12)
    t=np.arange(round(R*d))/R
    x=t*f
    n=len(t)
    attack=.004
    rel=min(.07,d*.28)
    if instr=='harp':
        y=sum(a*sin(x*k*(1+.000055*k*k))*np.exp(-t*(1.9+.68*k)) for k,a in enumerate([0,1,.46,.23,.08,.105,.044,.024,.021]))
        y+=.16*noise(n,1100,6000)*np.exp(-100*t)
        attack=.001
    elif instr=='keys':
        y=sin(x+.18*sin(2*x)*np.exp(-6*t))*np.exp(-1.9*t)+.25*sin(x*3.003)*np.exp(-4*t)+.13*sin(x*7.012)*np.exp(-18*t)
    elif instr=='vibe':
        y=(sin(x)+.24*sin(x*4.02)*np.exp(-6*t)+.11*sin(x*7.28)*np.exp(-13*t))*np.exp(-1.9*t)*(.95+.05*sin(5*t))
    elif instr=='chip':
        y=sum(sin(k*x)/k for k in range(1,16,2) if k*f<7900)*(.63+.37*np.exp(-25*t))
        rel=.012
    elif instr=='bass':
        p=x+.11*(1-np.exp(-65*t))
        y=np.tanh(1.33*sin(p)+.65*sin(2*p)+.5*sin(3*p)+.34*sin(4*p)*np.exp(-5*t))*np.exp(-1.3*t)
    elif instr in ('saw','bow','brass'):
        attack={'saw':.008,'bow':.14,'brass':.045}[instr]
        rel=min(.15,d*.25)
        vib=.003*sin(5.3*t)*np.minimum(1,t*3)*f/35
        p=x+vib
        if instr=='brass':
            y=sum(sin(k*p)*a for k,a in enumerate([0,.85,.66,.55,.31,.16,.12,.08,.06]))*(.65+.35*np.exp(-4*t))
        else:
            y=sum((sin(k*p)+sin(k*p*1.004)+sin(k*p*.996))/(3*k**1.18) for k in range(1,16) if k*f<7500)
            if instr=='saw': y*=.48+.52*np.exp(-7*t)
    elif instr=='flute':
        p=x+.046*sin(5.2*t)*np.minimum(1,t*5)
        y=sin(p)+.22*sin(2*p)+.075*sin(3*p)+.04*noise(n,1100,5200)
        attack=.039
    elif instr=='kick':
        p=57*t+3.3*(1-np.exp(-49*t))
        y=(sin(p)+.37*sin(2*p)+.18*sin(3*p))*np.exp(-9*t)+.3*noise(n,2300,6800)*np.exp(-180*t)
        attack=.0005
    elif instr=='snare':
        y=.68*sin(181*t+.16*(1-np.exp(-80*t)))*np.exp(-19*t)+noise(n,920,7950)*np.exp(-14*t)*1.15
        attack=.0004
    elif instr=='hat':
        y=(noise(n,4900,8080)+.07*sin(6431*t)+.09*sin(5190*t))*np.exp(-4.4*t/d)
        attack=.0004
    elif instr=='clap':
        y=sum(np.where(t>=s,np.exp(-36*(t-s)),0) for s in [0,.013,.028])*noise(n,720,5100)
        attack=.0005
    elif instr=='swell':
        y=noise(n,1100,7800)*np.sin(pi*t/(2*d))**3
    return y*np.minimum(1,t/attack)*np.clip((d-t)/rel,0,1)

tracks=[]
def begin(name,genre,bpm,bars,layers,reverb):
    global song,beat,mix
    beat=60/bpm
    # Round up to the nearest 256-sample player block
    size=int(np.ceil((4*bars*beat+.66)*64))
    song=dict(name=name,genre=genre,bpm=bpm,bars=bars,layers=layers,reverb=reverb,blocks=size)
    mix=np.zeros(size*768)
def put(inst,when,midi,length,gain):
    off=round(when*beat*R)
    y=tone(inst,midi,length*beat)
    size=min(len(y),len(mix)-off)
    if size>0: mix[off:off+size]+=gain*y[:size]
def finish():
    global mix
    # Early reflections with a short, decorrelated reverb tail
    t=np.arange(R)/R
    impulse=rng.normal(size=R)*np.exp(-5.4*t)*(t>.021)
    impulse=signal.sosfilt(signal.butter(2,[180,4650],fs=R,btype='band',output='sos'),impulse)
    impulse/=np.linalg.norm(impulse)
    mix+=song['reverb']*signal.fftconvolve(mix,impulse)[:len(mix)]
    mix=signal.sosfilt(signal.butter(2,62,fs=R,btype='high',output='sos'),mix)
    y=signal.resample_poly(mix,1,3,window=('kaiser',9))
    if song['layers']==12:
        for i in range(4):
            a=round(16*beat*rate*i)
            b=round(16*beat*rate*(i+1)) if i<3 else len(y)
            g=.18/np.std(y[a:b])
            if i:
                y[a:a+1024]*=np.linspace(prev,g,1024)
                a+=1024
            y[a:b]*=g
            prev=g
    y=.88*np.tanh(y*.215/np.std(y))
    y[:128]*=np.linspace(0,1,128)
    y[-8192:]*=np.linspace(1,0,8192)**2
    pcm=np.rint(y*32767).astype('<i2')
    song['peak']=round(float(abs(y).max()),4)
    song['rms']=round(float(np.std(y)),4)
    song['seconds']=len(pcm)/rate
    print(song)
    tracks.append((song,pcm))

begin('Glass Harbour','SOLO HARP',84,6,1,.23)
for i,(bass,ch) in enumerate([(50,[57,62,65,69,76]),(46,[53,58,62,65,72]),(41,[53,57,60,67,72]),(48,[55,60,64,67,74]),(43,[55,58,62,69,74]),(50,[57,62,65,69,74])]):
    put('harp',i*4,bass,3,.8)
    for k,j in enumerate(([0,1,3,2,4,3,2,1],[0,2,3,4,3,1,2,3])[i%2]):
        put('harp',i*4+k*.5+.03*(k%2),ch[j],2.1,[.65,.53,.88,.57,1,.65,.49,.5][k])
finish()

begin('Pixel Sprint','CHIPTUNE',144,10,3,.06)
for i in range(10):
    bass,ch=[(45,[69,72,76,79,81]),(41,[69,72,77,79,81]),(48,[67,72,76,79,84]),(43,[67,71,74,79,83]),(40,[68,71,76,80,83])][i%5]
    for k in range(8):
        put('bass',i*4+k*.5,bass+[0,12,7,12,0,12,7,10][k],.38,.47)
        put('chip',i*4+k*.5,ch[[0,2,1,2,3,2,1,2][k]]-12,.16,.24)
    seq=[(0,2,.56),(.75,1,.2),(1,0,.42),(1.5,2,.42),(2,3,.68),(2.75,4,.2),(3,3,.45),(3.5,1,.38)] if i%2==0 else [(0,2,.85),(1,1,.42),(1.5,0,.9),(2.75,1,.2),(3,2,.48),(3.5,3,.43)]
    for p,j,d in seq: put('chip',i*4+p,ch[j]+(0 if i<5 or j>2 else 12),d,.51)
finish()

begin('Last Tram','SWING JAZZ',105,8,5,.155)
for i,(bass,ch) in enumerate([(41,[57,60,64,67]),(38,[53,60,64,69]),(43,[58,62,65,69]),(36,[58,62,64,69]),(41,[57,60,64,67]),(45,[55,61,65,70]),(43,[58,62,65,69]),(41,[57,60,62,67])]):
    b=i*4
    for j in range(4):
        put('bass',b+j,bass+[0,7,12,10 if i%2 else 4][j],.87,.78)
        put('hat',b+j,0,.35,.29)
        if j%2:
            put('hat',b+j+.64,0,.14,.22)
            put('snare',b+j,0,.34,.19)
    for p,d in [(0,.75),(1.64,.87),(3.32,.42)]:
        for j,n in enumerate(ch): put('keys',b+p+j*.016,n,d,.36)
    line=([2,4,3,1,0,2],[4,2,1,3,1,0],[1,0,2,3,4,2],[4,3,1,0,1,2])[i%4]
    for p,d,j in zip([.03,.66,1.03,1.65,2.64,3.05],[.53,.29,.45,.91,.36,.83],line):
        put('vibe',b+p,(ch+[ch[0]+12])[j]+12,d,.68)
finish()

begin('Neon Viaduct','SYNTHWAVE',120,10,7,.13)
for i in range(10):
    b=i*4
    bass,ch=[(38,[57,62,65,69]),(34,[53,58,62,69]),(41,[57,60,65,67]),(36,[55,60,64,67]),(43,[58,62,65,69])][i%5]
    for n in ch: put('bow',b,n,3.96,.29)
    for j in range(4):
        put('kick',b+j,0,.78,1.25)
        put('hat',b+j+.5,0,.42,.48)
        if j%2: put('clap',b+j,0,.5,.5)
    for j in range(16):
        if j%4: put('bass',b+j*.25,bass+(12 if j%4==3 else 0),.21,.66)
        put('saw',b+j*.25,ch[[0,1,2,3,1,2,3,2][j%8]]+12,.21,.23)
    for p,j,d in [(0,2,1.32),(1.5,1,.43),(2,3,.68),(2.75,2,.42),(3.25,0,.69)]:
        put('saw',b+p,ch[(j+i%2)%4]+12,d,.72)
finish()

begin('Rain Circuit','DRUM AND BASS',168,14,9,.09)
for i in range(14):
    b=i*4
    bass,ch=[(40,[55,59,62,66]),(36,[55,59,64,67]),(43,[55,59,62,69]),(38,[57,62,66,69])][i%4]
    for n in ch: put('bow',b,n,4,.21)
    for p in ([0,2.5] if i%2==0 else [0,1.75,2.5,3.75]): put('kick',b+p,0,.69,1.18)
    for p in [1,3]:
        put('snare',b+p,0,.74,.96)
        put('clap',b+p+.025,0,.5,.41)
    for p in [.75,1.75,2.25,3.5]: put('snare',b+p,0,.26,.18)
    for j in range(16): put('hat',b+j*.25+(j%2)*.018,0,.18 if j%4!=2 else .37,[.39,.14,.52,.2][j%4])
    for p,d,j in [(0,1.36,0),(1.5,.42,12),(2,1.2,0),(3.5,.44,7)]:
        put('bass',b+p,bass+j,d,.79)
    for p in [.5,2.5]:
        for n in ch: put('keys',b+p,n,.43,.25)
    for p,j in [(0,3),(.75,1),(1.5,2),(2.25,0),(3,1)]:
        put('vibe',b+p,ch[(j+i%2)%4]+12,.92,.6)
    if i%4==3: put('swell',b+2,0,2,.41)
finish()

begin('Skyline','ORCHESTRAL BUILD',128,16,12,.21)
for i in range(16):
    b=i*4
    stage=i//4
    bass,ch=[(38,[50,57,62,65,69]),(34,[46,53,58,62,69]),(41,[53,57,60,65,69]),(36,[48,55,60,64,67])][i%4]
    seq=[0,2,3,4,3,1,2,3]
    for j,k in enumerate(seq): put('harp',b+.5*j,ch[k],1.3,.51)
    for p,n,d in [[(0,74,1.42),(1.5,76,.44),(2,77,1.2),(3.25,81,.69)],
                  [(0,79,1.74),(1.75,77,.66),(2.5,74,1.49)],
                  [(0,72,.72),(.75,74,.68),(1.5,77,1.49),(3,76,.99)],
                  [(0,72,.95),(1,67,.95),(2,74,1.93)]][i%4]:
        put('flute',b+p,n,d,.63)
        if stage>=2: put('bow',b+p,n-12,d,.43)
        if stage>=3: put('vibe',b+p,n+12,d,.27)
    if stage>=1:
        put('bow',b,bass+12,4,.59)
        for n in ch[2:]: put('bow',b,n,4,.32)
    if stage>=2:
        for j in range(4):
            put('bass',b+j,bass+7*(j%2),.9,.61)
            put('kick',b+j,0,.93,.8 if j%2==0 else .44)
        for j in [1,3]: put('snare',b+j,0,.6,.43)
    if stage>=3:
        for p in [.5,2.5]:
            for n in ch[1:4]: put('brass',b+p,n,1.28,.25)
        for j in range(8): put('hat',b+j*.5,0,.4,.32)
        put('swell',b+2,0,1.93,.55)
finish()

header=bytearray(512)
struct.pack_into('<8sII',header,0,b'ZOYIMIX1',rate,len(tracks))
pos=0
for i,(s,y) in enumerate(tracks):
    struct.pack_into('<IIHHI16s20s',header,16+64*i,pos,s['blocks'],s['bpm'],s['layers'],round(16*60/s['bpm']*64),s['name'].upper().encode(),s['genre'].encode())
    pos+=s['blocks']
pcm=b''.join(y.tobytes() for s,y in tracks)
(out/'Pocket Sessions.mix').write_bytes(header+pcm)
with wave.open(str(out/'Pocket Sessions.wav'),'w') as f:
    f.setparams((1,2,rate,pos*256,'NONE','NONE'))
    f.writeframes(pcm)
(out/'tracks.json').write_text(json.dumps([s for s,y in tracks],indent=2))

"""Training pairs: every WAV of a folder -> 8 kHz, a random level and tilt -> x.npy (clean) and y.npy (through AMBE).
usage: python3 prepare.py FOLDER ./ambe_roundtrip   (needs ffmpeg, numpy, scipy)"""
import glob,subprocess,numpy as np,sys
from multiprocessing.pool import ThreadPool
from scipy.signal import lfilter
fs=sorted(glob.glob(sys.argv[1]+'/*.wav'))
def f(a):
    i,p=a; r=np.random.default_rng(i)
    x=np.frombuffer(subprocess.run(['ffmpeg','-v','error','-i',p,'-ar','8000','-ac','1','-f','s16le','-'],capture_output=True).stdout,'<i2').astype(float)
    x=lfilter([1,-1],[1,-.95],x); t=r.uniform(-.4,.4); x=lfilter([1,t],[1],x)
    x*=10**(r.uniform(-30,-17)/20)*32768/(x.std()+1e-9); x=np.r_[x,np.zeros(-len(x)%160+320)].clip(-32700,32700).astype('<i2')
    y=np.frombuffer(subprocess.run(sys.argv[2],input=x.tobytes(),capture_output=True).stdout,'<i2')
    return x,y
R=ThreadPool(4).map(f,list(enumerate(fs)))
X=np.concatenate([a for a,_ in R]);Y=np.concatenate([b for _,b in R]); print(len(X)/8000/3600,'h')
def env(z): return np.sqrt(np.convolve(z.astype(float)**2,np.ones(80)/80,'same'))
a=env(X[:4000000]);b=env(Y[:4000000])
c={d:np.corrcoef(a[:-600],b[d:len(b)-600+d])[0,1] for d in range(0,320,20)};print(max(c,key=c.get),{k:round(v,3) for k,v in c.items()})
np.save('x.npy',X);np.save('y.npy',Y)

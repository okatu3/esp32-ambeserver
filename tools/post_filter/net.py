"""The post-filter's network (JAX). dstar_pc/post_filter.c is the same in C: change both together."""
import jax,jax.numpy as J,numpy as np
N,H=256,64; W=np.hanning(N+1)[:-1].astype('f4'); K=1/(np.sum(W**2)/H)
def stft(x,n=N,h=H,w=None):
    w=W if w is None else w; T=(x.shape[-1]-n)//h+1
    return J.fft.rfft(x[...,np.arange(T)[:,None]*h+np.arange(n)]*w)
def istft(S):
    f=J.fft.irfft(S)*W*K; B,T,_=f.shape; o=J.zeros((B,(T-1)*H+N)); return o.at[:,np.arange(T)[:,None]*H+np.arange(N)].add(f)
D=[1,2,4,8,16,1]; C=256
def init(k):
    ks=jax.random.split(k,20); g=lambda k,*s,sc=1.:jax.random.normal(k,s)*sc/np.sqrt(np.prod(s[:-1]))
    return dict(i=g(ks[0],129,C),ib=J.zeros(C),r=[(g(ks[1+i],3*C//2,C),J.zeros(C),g(ks[10+i],C,C//2),J.zeros(C//2),J.ones(C)) for i in range(len(D))],o=g(ks[19],C,129,sc=.05),ob=J.zeros(129))
def gain(p,S):
    f=(J.log10(J.abs(S)+1.)-2.)          # int16-scaled magnitudes
    h=jax.nn.gelu(f@p['i']+p['ib'])
    for d,(a,b,c,e,s) in zip(D,p['r']):
        z=h/J.sqrt(J.mean(h**2,-1,keepdims=True)+1e-3)*s
        z=z@c+e; q=lambda k:J.pad(z,((0,0),(k,0),(0,0)))[:,:z.shape[1]]
        h=h+jax.nn.gelu(J.concatenate([z,q(d),q(2*d)],-1)@a+b)
    return 10**(jax.nn.tanh((h@p['o']+p['ob']))*.75)    # +-15 dB
def run(p,y):
    y=J.pad(y,((0,0),(N,N))); S=stft(y); return istft(S*gain(p,S))[:,N:]

"""Trains the network of net.py on x.npy / y.npy (prepare.py), on a CPU (JAX) -> p.pkl.
usage: python3 train.py SECONDS [START.pkl]"""
import time,sys,pickle; from net import *
X=np.load('x.npy').astype('f4');Y=np.load('y.npy').astype('f4'); X=X[:-160];Y=Y[160:]
L=64*150; w={n:np.hanning(n+1)[:-1].astype('f4') for n in(128,256,512)}
def loss(p,x,y):
    o=run(p,y)[:,:L]; t=0
    for n in w:
        a=J.sqrt(J.abs(stft(o,n,n//4,w[n]))**2+1.);b=J.sqrt(J.abs(stft(x,n,n//4,w[n]))**2+1.); s=np.sqrt(n/256)
        t+=J.mean(J.abs((a/s)**.3-(b/s)**.3))+.15*J.mean(J.abs(J.log(a+30)-J.log(b+30)))
    return t
p=jax.tree.map(J.asarray,pickle.load(open(sys.argv[2],'rb'))) if len(sys.argv)>2 else init(jax.random.PRNGKey(0)); m=jax.tree.map(J.zeros_like,p);v=m;e=p
@jax.jit
def step(p,m,v,e,x,y,i,lr):
    l,g=jax.value_and_grad(loss)(p,x,y); n=J.sqrt(sum(J.sum(a**2) for a in jax.tree.leaves(g))); g=jax.tree.map(lambda a:a*J.minimum(1,1/n),g)
    m=jax.tree.map(lambda a,b:.9*a+.1*b,m,g);v=jax.tree.map(lambda a,b:.999*a+.001*b*b,v,g)
    p=jax.tree.map(lambda q,a,b:q-lr*(a/(1-.9**i))/(J.sqrt(b/(1-.999**i))+1e-8),p,m,v)
    return p,m,v,jax.tree.map(lambda a,b:.998*a+.002*b,e,p),l
r=np.random.default_rng(1);T=float(sys.argv[1]);t0=time.time();i=0;ls=[]
f=lambda q:np.maximum(q,0)
while (u:=(time.time()-t0)/T)<1:
    s=r.integers(0,len(X)-L,24);g=10**r.uniform(-.4,.3,(24,1)).astype('f4');ix=s[:,None]+np.arange(L); i+=1
    p,m,v,e,l=step(p,m,v,e,X[ix]*g,Y[ix]*g,float(i),1e-3*min(1,i/200)*(.02+.98*np.cos(u*np.pi/2)**2)); ls.append(float(l))
    if i%200==0: print(i,round(time.time()-t0),np.mean(ls[-200:]).round(4),flush=True); pickle.dump(jax.tree.map(np.asarray,e),open('p.pkl','wb'))
pickle.dump(jax.tree.map(np.asarray,e),open('p.pkl','wb'));print('done',i)

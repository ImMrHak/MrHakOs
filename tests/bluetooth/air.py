"""A Bluetooth adapter over the usbredir protocol, with keyboards and mice "in the air" behind it.

It does its own cryptography with python-cryptography, so that a mistake in bluetooth.cpp cannot
agree with itself. `flaw` makes a device dishonest: weak mirror curve check typo flood mute. Used by pair.py."""
import socket,struct,threading,os,time,random
from cryptography.hazmat.primitives.ciphers import Cipher,algorithms,modes
from cryptography.hazmat.primitives.cmac import CMAC
from cryptography.hazmat.primitives.asymmetric import ec
def aes(k,p): e=Cipher(algorithms.AES(k),modes.ECB()).encryptor(); return e.update(p)+e.finalize()
def cmac(k,m): c=CMAC(algorithms.AES(k)); c.update(m); return c.finalize()
def xor(a,b): return bytes(x^y for x,y in zip(a,b))
R=lambda b: bytes(b)[::-1]                      # everything below is highest byte first, R() turns what travels
def c1(k,r,preq,pres,iat,ia,rat,ra): return aes(k,xor(aes(k,xor(r,R(pres)+R(preq)+bytes([rat,iat]))),bytes(4)+ia+ra))
def f4(u,v,x,z): return cmac(x,u+v+bytes([z]))
def f5(w,n1,n2,a1,a2):
    t=cmac(bytes.fromhex('6C888391AAF5A53860370BDB5A6083BE'),w); g=lambda i: cmac(t,bytes([i])+b'btle'+n1+n2+a1+a2+b'\1\0'); return g(0),g(1)
def f6(w,n1,n2,r,io,a1,a2): return cmac(w,n1+n2+r+io+a1+a2)
def ah(k,r): return aes(k,bytes(13)+r)[13:]
MOUSE=bytes.fromhex('05010902a1018501 0901a100 05091901290315002501 95037501 8102 95017505 8101 0501 0930 0931 1601f8 26ff07 750c 9502 8106 0938 1581 257f 7508 9501 8106 c0c0'.replace(' ',''))
KEYS=bytes.fromhex('05010906a1018501 050719e029e715002501 75019508 8102 95017508 8101 95067508 150025ff 0507 1900 29ff 8100 c0 050c0901a1018502 1500 26ff03 1900 2aff03 7510 9501 8100 c0'.replace(' ',''))
class Dev:
    def __init__(s,name,addr,look,map,reports,io,sc,privacy,flaw=''):
        s.name,s.addr,s.map,s.io,s.sc,s.flaw=name,bytes.fromhex(addr),map,io,sc,flaw # addr: highest first
        s.look=look; s.irk=os.urandom(16) if privacy else None; s.bond=None; s.visible=True; s.link=None; s.pair={}; s.enc=False; s.typed=None
        u=lambda v: struct.pack('<H',v); d=s.db=[]   # handle, type, value
        def add(t,v): d.append([len(d)+1,t,bytes(v)]); return len(d)
        add(0x2800,u(0x1800)); add(0x2803,bytes([2])+u(3)+u(0x2A00)); add(0x2A00,name.encode())
        add(0x2800,u(0x180F)); add(0x2803,bytes([2])+u(6)+u(0x2A19)); add(0x2A19,b'\x50')
        add(0x2800,u(0x1812))
        h=add(0x2803,bytes([2])+u(9)+u(0x2A4B)); add(0x2A4B,map); s.h={}; s.cccs=[]
        for i in reports: h=len(d)+1; add(0x2803,bytes([0x1A])+u(h+1)+u(0x2A4D)); s.h[i]=add(0x2A4D,b''); s.cccs.append(add(0x2902,b'\0\0')); add(0x2908,bytes([i,1]))
        h=len(d)+1; add(0x2803,bytes([0xA])+u(h+1)+u(0x2A4D)); add(0x2A4D,b'\0'); add(0x2908,bytes([1,2]))  # lights
        add(0x2803,bytes([4])+u(len(d)+2)+u(0x2A4E)); add(0x2A4E,b'\1'); add(0x2800,u(0x180A))
    def ends(s): # of the services
        st=[h for h,t,_ in s.db if t==0x2800]; return [(a,(st[i+1]-1 if i+1<len(st) else 0xFFFF)) for i,a in enumerate(st)]
    def now(s): # the address it shows, highest first
        if not s.irk: return s.addr
        if not getattr(s,'cur',None): r=os.urandom(3); r=bytes([r[0]&0x3F|0x40])+r[1:]; s.cur=r+ah(s.irk,r)
        return s.cur
class Air:
    def __init__(s,path,devs,log,intel=False,passkey=lambda: None):
        s.devs,s.intel,s.passkey=devs,intel,passkey; s.log=open(log,'w',1); s.boot=intel; s.scan=False; s.active=False; s.out=[]; s.reads=[]; s.buf=b''; s.me=None; s.nexth=0x40; s.wait=None; s.css=0; s.l=threading.RLock()
        s.sock=socket.socket(socket.AF_UNIX); s.sock.bind(path); s.sock.listen(1); threading.Thread(target=s.serve,daemon=True).start()
    def say(s,*a): s.log.write(' '.join(str(x) for x in a)+'\n')
    # ---- USB
    def send(s,t,i,b):
        with s.l: s.c.sendall(struct.pack('<II',t,len(b))+(struct.pack('<Q',i) if s.wide else struct.pack('<I',i))+b)
    def read(s,n):
        b=b''
        while len(b)<n:
            k=s.c.recv(n-len(b))
            if not k: raise EOFError
            b+=k
        return b
    def ev(s,code,p):
        b=bytes([code,len(p)])+bytes(p)
        if s.boot and not (os.environ.get('MIX') and p[1:3] in (b'\x05\xfc',b'\x0d\xfc')): return s.data(b)
        with s.l:
            for i in range(0,len(b),16): s.n+=1; s.send(103,s.n,struct.pack('<BBH',0x81,0,len(b[i:i+16]))+b[i:i+16])
    def data(s,b):
        with s.l: s.out+=[b[i:i+64] for i in range(0,len(b),64)]; s.flush()
    def flush(s):
        while s.out and s.reads: i=s.reads.pop(0); d=s.out.pop(0); s.send(101,i,struct.pack('<BBHIH',0x82,0,len(d),0,0)+d)
    def serve(s):
        s.c,_=s.sock.accept(); s.wide=False; s.n=1000
        v,p=(0x8087,0x0AAA) if s.intel else (0x0A12,1)
        dev=bytes([18,1,0,2,0xE0,1,1,64])+struct.pack('<HHH',v,p,0x100)+bytes([0,0,0,1])
        ep=lambda a,k,m,i: bytes([7,5,a,k])+struct.pack('<H',m)+bytes([i])
        conf=bytes([9,4,0,0,3,0xE0,1,1,0])+ep(0x81,3,16,1)+ep(0x82,2,64,0)+ep(2,2,64,0)+bytes([9,4,1,0,2,0xE0,1,1,0])+ep(0x83,1,0,1)+ep(3,1,0,1)+bytes([9,4,1,1,2,0xE0,1,1,0])+ep(0x83,1,9,1)+ep(3,1,9,1)
        conf=bytes([9,2])+struct.pack('<H',9+len(conf))+bytes([2,1,0,0xa0,50])+conf
        s.send(0,0,b'fake adapter'.ljust(64,b'\0')+struct.pack('<I',1<<1|1<<4|1<<5|1<<6))
        try:
            while True:
                t,n=struct.unpack('<II',s.read(8)); i=struct.unpack('<Q',s.read(8))[0] if s.wide else struct.unpack('<I',s.read(4))[0]; b=s.read(n)
                if t==0:
                    s.wide=bool(struct.unpack('<I',b[64:68])[0]&(1<<5)) if n>=68 else False
                    ty=[255]*32; iv=[0]*32; fi=[0]*32; mp=[0]*32; ty[0]=ty[16]=0; mp[0]=mp[16]=64; ty[17]=3; iv[17]=1; mp[17]=16; ty[18]=ty[2]=2; mp[18]=mp[2]=64
                    s.send(4,0,struct.pack('<I',2)+bytes([0,1]+[0]*30)+bytes([0xE0]*2+[0]*30)+bytes([1,1]+[0]*30)+bytes([1,1]+[0]*30))
                    s.send(5,0,bytes(ty)+bytes(iv)+bytes(fi)+struct.pack('<32H',*mp)); s.send(1,0,struct.pack('<BBBBHHH',1,0xE0,1,1,v,p,0x100))
                elif t==6: s.send(8,i,bytes([0,b[0]]))
                elif t==9: s.send(11,i,bytes([0,b[0],b[1]]))
                elif t in (15,16): s.send(17,i,bytes([0,b[0]]))
                elif t==100:
                    e,rq,rt,st,val,idx,ln=struct.unpack('<BBBBHHH',b[:10]); d=b''
                    if rt==0x80 and rq==6: d={1:dev,2:conf}.get(val>>8,b'')[:ln]
                    s.send(100,i,struct.pack('<BBBBHHH',e,rq,rt,0 if d or not rt&0x80 else 4,val,idx,len(d) if rt&0x80 else ln)+d)
                    if rt==0x20: s.command(b[10:])
                elif t==101:
                    if b[0]&0x80:
                        with s.l: s.reads.append(i); s.flush()
                    else: s.send(101,i,b[:1]+b'\0'+b[2:10]); s.bulk(b[10:])
                elif t==21:
                    with s.l:
                        if i in s.reads: s.reads.remove(i)
        except (EOFError,OSError): pass
        except Exception:
            import traceback; s.say('BROKEN',traceback.format_exc())
    # ---- commands
    def done(s,op,p=b'\0'): s.ev(0x0E,bytes([1])+struct.pack('<H',op)+p)
    def status(s,op,v=0): s.ev(0x0F,bytes([v,1])+struct.pack('<H',op))
    def command(s,b):
        op,n=struct.unpack('<HB',b[:3]); p=b[3:]; assert n==len(p),(n,b)
        if op!=0xFC09 or not s.css%200: s.say(f'command {op:04x}',p[:40].hex())
        if s.boot and op not in (0xFC05,0xFC0D,0xFC09,0xFC01): return s.say('NOT ALLOWED YET')
        if op==0xFC05: s.done(op,bytes([0,0x37,0x11,0x10,6 if s.boot else 0x23,1,0,0,0,0]))
        elif op==0xFC0D: s.done(op,bytes([0,0,0,0,0,1,1,0,0,0,0,0,0])+bytes(12))
        elif op==0xFC09:
            s.css+=1; s.img=getattr(s,'img',b'')+p[1:]; s.kinds=getattr(s,'kinds',[])
            if not s.kinds or s.kinds[-1]!=p[0]: s.kinds.append(p[0])
            s.done(op)
            if len(s.img)==len(s.file)-4: ok=s.img==s.file[:384]+s.file[388:] and s.kinds==[0,3,2,1]; s.say('whole program came, right:',ok); s.ev(0xFF,bytes([6,0 if ok else 1,9,0xFC,0]))
        elif op==0xFC01: s.say('start at',p[4:].hex()); time.sleep(.3); s.data(bytes([0xFF,7,2,0,0,0,0,0,0])); s.boot=False
        elif op==0x2002: s.done(op,bytes([0])+struct.pack('<HB',27,4))
        elif op==0x2005: s.me=R(p); s.say('our address',s.me.hex()); s.done(op)
        elif op==0x200B: s.active=p[0]==1; s.done(op)
        elif op==0x200C: s.scan=p[0]==1; s.done(op)
        elif op==0x200D: s.status(op); s.wait=R(p[6:12]); assert p[12]==1 and p[4]==0
        elif op==0x200E:
            s.done(op)
            if s.wait: s.wait=None; s.ev(0x3E,bytes([1,2])+bytes(17))
        elif op==0x2019:
            s.status(op); h=struct.unpack('<H',p[:2])[0]; d=s.of(h); k=R(p[12:]); rnd,ed=p[2:10],p[10:12]
            stk=d.pair.pop('stk',None); right=stk or (d.bond and d.bond[0]==k and (d.bond[1],d.bond[2])==(rnd,ed) and k); ok=right==k
            s.say(d.name,'encryption',ok)
            if not d.bond and not stk: s.ev(0x3E,b'') if 0 else s.ev(0x08,bytes([6])+p[:2]+b'\0'); return
            s.ev(0x08,bytes([0 if ok else 5])+p[:2]+bytes([ok])); d.enc=ok
            if ok and stk: s.keys(d)
        elif op==0x0406: s.status(op); h=struct.unpack('<H',p[:2])[0]; s.hang(s.of(h),0x16)
        elif op in (0x0C03,): s.scan=False; [s.hang(d,None) for d in s.devs if d.link]; s.done(op)
        elif op==0x2013: s.status(op)
        elif op in (0x0C01,0x0C6D,0x2001,0xFC52): s.done(op)
        else: s.done(op,b'\1')
    def of(s,h): return next(d for d in s.devs if d.link==h)
    def hang(s,d,why):
        h,d.link,d.enc,d.pair=d.link,None,False,{}; d.cur=None if d.bond else getattr(d,'cur',None)
        if why is not None: s.ev(5,b'\0'+struct.pack('<HB',h,why))
    def tick(s): # called often: adverts and calls
        for d in s.devs:
            if d.link or not d.visible: continue
            a=d.now()
            if s.scan:
                u=bytes([3,3,0x12,0x18,3,0x19])+struct.pack('<H',d.look); s.ev(0x3E,bytes([2,1,0,1])+R(a)+bytes([len(u)])+u+b'\xc8')
                nm=d.name.encode(); nm=bytes([len(nm)+1,9])+nm
                if s.active: s.ev(0x3E,bytes([2,1,4,1])+R(a)+bytes([len(nm)])+nm+b'\xc8')
                d.shown=getattr(d,'shown',[])[-60:]+[a]
            if s.wait and s.wait in getattr(d,'shown',[]):
                d.seen=s.wait; d.link=s.nexth; s.nexth+=1; s.wait=None; d.enc=False; d.rx=b''
                s.ev(0x3E,bytes([1,0])+struct.pack('<HBB',d.link,0,1)+R(d.seen)+struct.pack('<HHHB',24,0,400,0)); s.say(d.name,'linked')
                s.l2(d,5,bytes([0x12,7,8,0])+struct.pack('<HHHH',6,9,44,216)); s.l2(d,6,bytes([0x0B,1])) # wishes about the link
                if 'flood' in d.flaw:
                    for _ in range(300): s.l2(d,random.choice([4,5,6,7]),os.urandom(random.randrange(1,60)))
    # ---- data
    def l2(s,d,cid,m):
        b=struct.pack('<HH',len(m),cid)+m
        for i in range(0,len(b),27): k=b[i:i+27]; s.data(struct.pack('<HH',d.link|(0x2000 if not i else 0x1000),len(k))+k)
    def bulk(s,b):
        if s.boot: return s.command(b)
        h,n=struct.unpack('<HH',b[:4]); assert n==len(b)-4 and n<=27; s.ev(0x13,bytes([1])+struct.pack('<HH',h&0xFFF,1))
        try: d=s.of(h&0xFFF)
        except StopIteration: return
        d.rx=(d.rx if h>>12&3==1 else b'')+b[4:]
        if len(d.rx)>=4 and len(d.rx)==4+struct.unpack('<H',d.rx[:2])[0]:
            c=struct.unpack('<H',d.rx[2:4])[0]; m=d.rx[4:]
            if c==4: s.att(d,m)
            elif c==6: s.smp(d,m)
            else: s.say(d.name,'signal',m.hex())
    def att(s,d,m):
        op=m[0]; a=lambda b: s.l2(d,4,bytes(b)); u=lambda i: struct.unpack('<H',m[i:i+2])[0]
        if op&1 or op==0x1E: return
        no=lambda e=0x0A: a([1,op,m[1],m[2],e])
        if 'mute' in d.flaw and op==0x0A: return
        if op==2: return a([3,64,0])
        if not d.enc: return no(5)
        if op==0x10:
            r=[(x,e,d.db[x-1][2]) for x,e in d.ends() if u(1)<=x<=u(3)]
            return a(bytes([0x11,6])+b''.join(struct.pack('<HH',x,e)+v for x,e,v in r[:3])) if r else no()
        if op==8:
            r=[(h,v) for h,t,v in d.db if t==u(5) and u(1)<=h<=u(3)]
            return a(bytes([9,7])+b''.join(struct.pack('<H',h)+v for h,v in r[:3])) if r else no()
        if op==4:
            r=[(h,t) for h,t,_ in d.db if u(1)<=h<=u(3)]
            return a(bytes([5,1])+b''.join(struct.pack('<HH',h,t) for h,t in r[:5])) if r else no()
        if op in (0x0A,0x0C): v=d.db[u(1)-1][2]; o=u(3) if op==0x0C else 0; return a(bytes([op+1])+v[o:o+22])
        if op==0x12: d.db[u(1)-1][2]=m[3:]; s.say(d.name,'write',u(1),m[3:].hex()); return a([0x13])
        no(6)
    def report(s,d,i,b):
        if d.link and d.enc and d.db[d.h[i]][2]==b'\1\0': s.l2(d,4,bytes([0x1B])+struct.pack('<H',d.h[i])+b); return True
        return False
    # ---- pairing, as the device
    def smp(s,d,m):
        p=d.pair; op=m[0]; a=lambda b: s.l2(d,6,bytes(b)); ia,ra=s.me,d.seen
        if op==1:
            p['preq']=m; auth=1|(4 if d.io==2 else 0)|(8 if d.sc else 0); p['pres']=bytes([2,d.io,0,auth,7 if 'weak' in d.flaw else 16,0,m[6]&((0 if d.sc else 1)|(2 if d.irk else 0))]); p['i']=0; s.say(d.name,'pairing',m.hex(),p['pres'].hex()); return a(p['pres'])
        if op==5: s.say(d.name,'we were refused',m.hex()); p.clear(); return
        def key(): # the number, as a person would type it
            if d.io!=2: return 0
            for _ in range(200):
                v=s.passkey()
                if v is not None: d.typed=v; return (v+1)%1000000 if 'typo' in d.flaw else v
                time.sleep(.05)
            return 0
        if not d.sc:
            if op==3: tk=key().to_bytes(16,'big'); p['tk']=tk; p['mc']=R(m[1:]); p['r']=os.urandom(16); a(bytes([3])+(m[1:] if 'mirror' in d.flaw else R(c1(tk,p['r'],p['preq'],p['pres'],1,ia,1,ra))))
            elif op==4:
                mr=R(m[1:])
                if c1(p['tk'],mr,p['preq'],p['pres'],1,ia,1,ra)!=p['mc']: s.say(d.name,'confirm WRONG'); return a([5,4])
                a(bytes([4])+R(p['r'])); p['stk']=aes(p['tk'],p['r'][8:]+mr[8:])
            return
        A,B=bytes([1])+ia,bytes([1])+ra
        if op==12:
            p['sk']=ec.generate_private_key(ec.SECP256R1()); q=p['sk'].public_key().public_numbers(); p['pkb']=q.x.to_bytes(32,'big'); p['pka']=R(m[1:33]); y=R(m[33:65])
            if 'curve' in d.flaw: return a(bytes([12])+os.urandom(64))
            if 'mirror' in d.flaw: return a(m)
            a(bytes([12])+R(p['pkb'])+R(q.y.to_bytes(32,'big'))); p['dh']=p['sk'].exchange(ec.ECDH(),ec.EllipticCurvePublicNumbers(int.from_bytes(p['pka'],'big'),int.from_bytes(y,'big'),ec.SECP256R1()).public_key())
            p['pass']=0
            if d.io!=2: p['nb']=os.urandom(16); a(bytes([3])+R(f4(p['pkb'],p['pka'],p['nb'],0)))
        elif op==3:
            if 'pass' not in p or not p['i']: p['pass']=key()
            p['z']=0x80|(p['pass']>>p['i']&1); p['ca']=R(m[1:]); p['nb']=os.urandom(16); a(bytes([3])+R(f4(p['pkb'],p['pka'],p['nb'],p['z'])))
        elif op==4:
            p['na']=R(m[1:])
            if d.io==2 and f4(p['pka'],p['pkb'],p['na'],p['z'])!=p['ca']: s.say(d.name,'confirm WRONG',p['i']); return a([5,4])
            a(bytes([4])+R(p['nb'])); p['i']+=1
        elif op==13:
            mac,ltk=f5(p['dh'],p['na'],p['nb'],A,B); r=p['pass'].to_bytes(16,'big'); io=lambda x: bytes([x[3],x[2],x[1]])
            if f6(mac,p['na'],p['nb'],r,io(p['preq']),A,B)!=R(m[1:]): s.say(d.name,'check WRONG'); return a([5,11])
            e=f6(mac,p['nb'],p['na'],r,io(p['pres']),B,A); a(bytes([13])+R(e if 'check' not in d.flaw else os.urandom(16))); p['stk']=ltk; d.bond=(ltk,bytes(8),b'\0\0'); s.say(d.name,'keys agree')
    def keys(s,d):
        a=lambda b: s.l2(d,6,bytes(b)); k=d.pair.get('pres',bytes(7))[6]
        if k&1: d.bond=(os.urandom(16),os.urandom(8),os.urandom(2)); a(bytes([6])+R(d.bond[0])); a(bytes([7])+d.bond[2]+d.bond[1])
        if k&2: a(bytes([8])+R(d.irk)); a(bytes([9,1])+R(d.addr))

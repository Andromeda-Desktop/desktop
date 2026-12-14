import json,sys
from pathlib import Path
from PIL import Image
root=Path(sys.argv[1])
for scale in ('1','1.5'):
    pairs=0
    for aff in ('width-1180','width-1024','width-860','width-760','width-680','width-600','search-open'):
        va,vb=[root/f'{v}-{scale}'/aff for v in ('before','after')]
        if not all(x.with_suffix('.geometry').exists() for x in (va,vb)):continue
        a,b=[x.with_suffix('.geometry').read_text().split() for x in (va,vb)]
        if len(a)!=10 or len(b)!=10:continue
        acc=tuple(map(float,a[1:]))
        bcc=tuple(map(float,b[1:]))
        ax,ay,aw,ah,agx,agy,agw,agh,ar=acc
        bx,by,bw,bh,bgx,bgy,bgw,bgh,br=bcc
        aserr=agx+agw/2-(ax+aw/2)
        bserr=bgx+bgw/2-(bx+bw/2)
        print(scale,aff,a[0],b[0],"shift",round(by-ay,3),"size",aw,ah,bw,bh,"center error",round(aserr,3),round(bserr,3))
        if abs(ar-br)>1 or aw<10 or bw<10 or a[0]!=b[0]:continue
        if aff=='search-open':
            assert a[0]=='false'
            assert abs(bserr-aserr)<=1 and abs(by-ay-4)<=.5
        elif a[0]=='true':
            pairs+=1
            assert abs(bserr)<=.5 and abs(aserr)>1 and abs(by-ay-4)<=.5
        for x,y in [(va,ay),(vb,by)]:
            raw=json.loads(x.with_suffix('.window').read_text())
            sf=float(scale)
            pic=Image.open(x.with_suffix('.png'))
            left,top=round(raw['x']*sf),round(raw['y']*sf)
            crop=pic.crop((max(0,left-2),max(0,top-4),min(pic.width,left+round(raw['w']*sf)+2),min(pic.height,top+round((y+57)*sf))))
            if crop.width>0 and crop.height>0:crop.save(x.parent/(x.name+'-crop.png'))
    assert pairs, f'no paired collapsed Search at scale {scale}'

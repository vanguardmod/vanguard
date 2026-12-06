"""Reproducible selective color edit of original Vanguard Allies 128x128 atlas.
Usage: python brighten_allies_dogtag.py ORIGINAL.tga OUTPUT.tga
Requires Pillow and NumPy. Never overwrites input.
"""
import sys
from pathlib import Path
import numpy as np
from PIL import Image

def edit(source, target):
    source,target=Path(source),Path(target)
    if source.resolve()==target.resolve(): raise ValueError('Use a separate output path.')
    a=np.array(Image.open(source).convert('RGB'),dtype=np.int16)
    assert a.shape==(128,128,3)
    y,x=np.indices(a.shape[:2]); r,g,b=a.transpose(2,0,1)
    # Original atlas: face x=0..95, edge x=96..111, chain x=112..127.
    # Exact original olive color families; nonmatching glyph and antialias pixels preserved.
    face=(x<96)&(g-r==7)&(g-b==44)
    edge=(x>=96)&(x<112)&(g-r==5)&(g-b==24)
    sign=(x>=24)&(x<72)&(y>=36)&(y<50)
    mask=(face|edge)&~sign
    lum=a@np.array([.2126,.7152,.0722]); chroma=a-lum[...,None]
    # +15% encoded luma, 15% lower chroma; no shader/emission change.
    result=np.clip(np.rint(lum[...,None]*1.15+chroma*.85),0,255).astype(np.uint8)
    out=a.astype(np.uint8); out[mask]=result[mask]
    assert np.array_equal(out[~mask],a[~mask])
    assert np.array_equal(out[:,112:],a[:,112:])
    assert np.array_equal(out[sign],a[sign])
    Image.fromarray(out).save(target)
    print(f'Changed {np.count_nonzero(np.any(out!=a,axis=2))} pixels; mean encoded luma increase: {(out[mask]@np.array([.2126,.7152,.0722])).mean()/lum[mask].mean()-1:.2%}')
    return out
if __name__=='__main__': edit(*sys.argv[1:])

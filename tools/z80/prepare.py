"""Derive native Z80 RAM programs from an unchanged original cartridge.

Recipes contain identity, extraction offsets and runtime upload/copy metadata.
Images and generated C stay in the build tree; no cartridge bytes are modified.
"""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
from functools import lru_cache

RAM_SIZE=8192

def number(value):
    return int(value,0) if isinstance(value,str) else int(value)

@lru_cache(maxsize=1)
def decoder(build_dir):
    core=Path(__file__).resolve().parents[2]/'external/shared-cores/recomp-compression-core'
    sys.path.insert(0,str(core/'tools'))
    try:
        from build_decoder import load_host
        return load_host(build_dir)
    finally:
        sys.path.pop(0)

def compressed(rom,segment,start,build_dir):
    kind=segment['kind']
    if not 0<=start<len(rom):raise ValueError('Program offset outside cartridge')
    core=decoder(build_dir)
    if kind=='kosinski':
        return core.decode(core.KOSINSKI,rom[start:],RAM_SIZE)[0]
    end=start+number(segment['size'])
    if not start<end<=len(rom):raise ValueError('Saxman input outside cartridge')
    # The original 68000 GetByte exits before using the last byte.
    return core.decode(core.SAXMAN,rom[start:end-1],RAM_SIZE,
                       allow_empty=True,saxman_full_window=True)[0]

def ram_image(rom,spec,build_dir):
    image=bytearray(RAM_SIZE)
    for segment in spec.get('segments',[]):
        kind=segment.get('kind','raw');offset=number(segment['offset'])
        if kind in ('kosinski','saxman'):data=compressed(rom,segment,offset,build_dir)
        elif kind=='raw':
            size=number(segment['size']);data=rom[offset:offset+size]
            if offset<0 or len(data)!=size:raise ValueError('Program segment outside cartridge')
        else:raise ValueError('Unknown native Z80 extraction '+kind)
        destination=number(segment.get('destination',0))
        if not 0<=destination<=RAM_SIZE-len(data):raise ValueError('Program upload exceeds Z80 RAM')
        image[destination:destination+len(data)]=data
    for patch in spec.get('writes',[]):
        destination=number(patch['destination']);data=bytes.fromhex(patch['bytes'])
        if not 0<=destination<=RAM_SIZE-len(data):raise ValueError('Program write exceeds Z80 RAM')
        image[destination:destination+len(data)]=data
    return image

def main():
    ap=argparse.ArgumentParser(description=__doc__)
    for key in ('rom','recipe','output','compiler'):ap.add_argument('--'+key,required=True,type=Path)
    ap.add_argument('--software',type=Path)
    args=ap.parse_args()
    rom=args.rom.read_bytes();recipe=json.loads(args.recipe.read_text(encoding='utf-8'))
    digest=hashlib.sha256(rom).hexdigest()
    if recipe.get('format')!=1 or digest not in recipe['rom_sha256']:
        ap.error('Native Z80 recipe does not match the original cartridge identity')
    output=args.output.resolve();output.mkdir(parents=True,exist_ok=True)
    images=[];identities=[]
    def save(name,image):
        path=output/(name+'.bin');data=bytes(image)
        if len(data)!=RAM_SIZE:raise ValueError('Invalid native Z80 RAM image')
        if not path.exists() or path.read_bytes()!=data:path.write_bytes(data)
        images.append(path);identities.append(dict(name=name,sha256=hashlib.sha256(data).hexdigest()))
    save('reset',bytearray(RAM_SIZE))
    for index,spec in enumerate(recipe['images']):save('program-'+str(index),ram_image(rom,spec,output/'compression'))
    if args.software:
        software=args.software.read_bytes()
        for index,spec in enumerate(recipe.get('software_images',[])):
            signature=bytes.fromhex(spec['signature']);start=software.find(signature)
            if start<0:ap.error('Software Z80 program signature is missing')
            size=number(spec['size']);data=software[start:start+size]
            if len(data)!=size or size>RAM_SIZE:ap.error('Software Z80 program bounds differ')
            image=bytearray(data.ljust(RAM_SIZE,b'\0'));save('software-'+str(index),image)
            for copy in spec.get('runtime_copies',[]):
                source=number(copy['source']);destination=number(copy['destination']);size=number(copy['size'])
                if min(source,destination,size)<0 or max(source+size,destination+size)>RAM_SIZE:ap.error('Software runtime copy exceeds RAM')
                image[destination:destination+size]=image[source:source+size]
            if spec.get('runtime_copies'):save('software-running-'+str(index),image)
    (output/'inputs.json').write_text(json.dumps(dict(rom_sha256=digest,recipe_sha256=hashlib.sha256(args.recipe.read_bytes()).hexdigest(),images=identities),indent=2),encoding='utf-8')
    subprocess.run([str(args.compiler),str(output),*[str(p) for p in images]],check=True)

if __name__=='__main__':main()

"""Derive native Z80 RAM programs from an unchanged original cartridge.

Recipes contain identity, extraction offsets and runtime upload/copy metadata.
Images and generated C stay in the build tree; no cartridge bytes are modified.
"""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess

RAM_SIZE=8192

def number(value):
    return int(value,0) if isinstance(value,str) else int(value)

def kosinski(rom,start):
    position=start+2
    bits=int.from_bytes(rom[start:start+2],'little');left=16;out=bytearray()
    def byte():
        nonlocal position
        if position>=len(rom):raise ValueError('Truncated Kosinski program')
        result=rom[position];position+=1;return result
    def bit():
        nonlocal bits,left
        result=bits&1;bits>>=1;left-=1
        if not left:bits=byte()|(byte()<<8);left=16
        return result
    while True:
        if bit():out.append(byte())
        else:
            if not bit():count=2+(bit()<<1)+bit();offset=byte()-256
            else:
                a,b=byte(),byte();offset=(0xe000|((b&0xf8)<<5)|a)-65536;count=b&7
                if count:count+=2
                else:
                    count=byte()
                    if not count:break
                    if count==1:continue
                    count+=1
            if len(out)+offset<0:raise ValueError('Invalid Kosinski dictionary')
            for _ in range(count):out.append(out[len(out)+offset])
        if len(out)>RAM_SIZE:raise ValueError('Kosinski program exceeds Z80 RAM')
    return out

def saxman(rom,start,size):
    position=start;end=start+size;out=bytearray()
    if not 0<=start<end<=len(rom):raise ValueError('Saxman input outside cartridge')
    def byte():
        nonlocal position
        # The original 68000 loader exits on its last GetByte, before using it.
        if position>=end-1:raise EOFError
        value=rom[position];position+=1;return value
    try:
        while True:
            flags=byte()
            for bit in range(8):
                if flags&(1<<bit):out.append(byte())
                else:
                    a,b=byte(),byte();source=(((b&0xf0)<<4)|a)+0x12
                    source=(source&0xfff)|(len(out)&0xf000)
                    if source>=len(out):source-=0x1000
                    for _ in range((b&15)+3):
                        out.append(out[source] if source>=0 else 0);source+=1
                if len(out)>RAM_SIZE:raise ValueError('Saxman program exceeds Z80 RAM')
    except EOFError:
        return out

def ram_image(rom,spec):
    image=bytearray(RAM_SIZE)
    for segment in spec.get('segments',[]):
        kind=segment.get('kind','raw');offset=number(segment['offset'])
        if kind=='kosinski':data=kosinski(rom,offset)
        elif kind=='saxman':data=saxman(rom,offset,number(segment['size']))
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
    for index,spec in enumerate(recipe['images']):save('program-'+str(index),ram_image(rom,spec))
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

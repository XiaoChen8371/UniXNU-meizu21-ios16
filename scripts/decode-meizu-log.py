#!/usr/bin/env python3
"""Restore MZLOG1 optical logs from photos/video; require every page and CRC.

Dependencies: pillow zxing-cpp lz4; ffmpeg for video.
Example: python decode-meizu-log.py recording.mp4 -o meizu21-boot.log
"""
import argparse, base64, json, subprocess, tempfile, zlib
from pathlib import Path
import lz4.block
from PIL import Image,ImageOps
import zxingcpp

class LogPages:
    def __init__(self): self.sessions={}

    def add(self, text):
        if not text.startswith(('MZLOG1:','MZLOG2:')): return False
        fields=text.split(':',7)
        if len(fields)!=8: raise ValueError('Malformed MZLOG1 page')
        _, checksum, raw, packed, total, index, chunk_crc, encoded=fields
        piece=768 if fields[0]=='MZLOG2' else 384
        checksum=int(checksum,16);raw=int(raw);packed=int(packed);total=int(total);index=int(index)
        if not (0<raw<=2*1024*1024 and 0<packed<=2200000 and total==(packed+piece-1)//piece and 0<=index<total):
            raise ValueError('Invalid log page sizes or index')
        chunk=base64.b64decode(encoded,validate=True)
        if len(chunk)!=min(piece,packed-index*piece) or zlib.crc32(chunk)!=int(chunk_crc,16):
            raise ValueError('Log page failed length/CRC validation')
        key=(checksum,raw,packed,total)
        pages=self.sessions.setdefault(key,{})
        if index in pages and pages[index]!=chunk: raise ValueError('Conflicting copies of a page')
        fresh=index not in pages;pages[index]=chunk
        return fresh

    def restore(self):
        if len(self.sessions)!=1:
            raise ValueError('Expected one boot log; found %d sessions. Record one boot per video.'%len(self.sessions))
        key,pages=next(iter(self.sessions.items()))
        checksum,raw,packed,total=key
        missing=[i+1 for i in range(total) if i not in pages]
        if missing: raise ValueError('Missing QR pages (1-based): '+','.join(map(str,missing)))
        data=lz4.block.decompress(b''.join(pages[i] for i in range(total)),uncompressed_size=raw)
        if len(data)!=raw or zlib.crc32(data)!=checksum: raise ValueError('Reassembled log failed length/CRC validation')
        return data,{'crc32':f'{checksum:08x}','bytes':raw,'compressed_bytes':packed,'pages':total,
                     'all_pages_present':True,'crc_verified':True,
                     'capture_truncation_reported':b'LOG TRUNCATED:' in data,
                     'firmware_capture_present':b'== RETAINED UEFI SERIAL LOG ==' in data,
                     'scope':'retained UEFI serial, loader and XNU buffers; capture remains bounded by firmware/kernel buffer sizes'}

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('inputs',nargs='+',type=Path)
    parser.add_argument('-o','--output',type=Path,required=True)
    args=parser.parse_args();pages=LogPages();scanned=0
    def scan(path):
        nonlocal scanned
        with Image.open(path) as image:
            image=ImageOps.exif_transpose(image).convert('RGB')
            codes=zxingcpp.read_barcodes(image,try_rotate=True,try_downscale=True)
            # Real phone photos lost the top code at whole-image resolution.
            # An enlarged top-center crop recovered both missing chunks.
            found=sum(code.text.startswith(('MZLOG1:','MZLOG2:')) for code in codes)
            if found<3:
                w,h=image.size
                crop=image.crop((int(w*.2),int(h*.2),int(w*.8),int(h*.5)))
                crop=crop.resize((crop.width*2,crop.height*2),Image.Resampling.LANCZOS)
                codes+=zxingcpp.read_barcodes(crop,try_rotate=True,try_downscale=True)
        scanned+=1
        for code in codes:
            if pages.add(code.text):
                for key,items in pages.sessions.items(): print(f'Log {key[0]:08x}: {len(items)}/{key[3]} pages',flush=True)
    for path in args.inputs:
        if path.suffix.lower() in ('.png','.jpg','.jpeg','.webp','.bmp'):scan(path)
        elif path.is_dir():
            for image in sorted(path.glob('*.png')):scan(image)
        else:
            with tempfile.TemporaryDirectory(prefix='meizu-qr-') as d:
                subprocess.run(['ffmpeg','-hide_banner','-loglevel','error','-i',str(path),
                                '-vf','fps=2','-q:v','2',str(Path(d)/'%06d.jpg')],check=True)
                for frame in sorted(Path(d).glob('*.jpg')):scan(frame)
    data,metadata=pages.restore()
    args.output.parent.mkdir(parents=True,exist_ok=True);args.output.write_bytes(data)
    metadata['frames_scanned']=scanned
    args.output.with_suffix(args.output.suffix+'.json').write_text(json.dumps(metadata,indent=2)+'\n')
    print(f'Verified {len(data)} bytes -> {args.output}')

if __name__=='__main__':
    try:main()
    except (ValueError,subprocess.CalledProcessError) as error:raise SystemExit(str(error))

#!/usr/bin/env python3
"""Create fresh, entirely synthetic MyFm viewer inputs. No device access."""
from pathlib import Path
import argparse, hashlib, struct, zlib

def png(width, height):
    def chunk(name, data):
        return struct.pack('>I',len(data))+name+data+struct.pack('>I',zlib.crc32(name+data))
    def row(y):
        first=b'\xff\x47\x39' if y<height//2 else b'\x36\xa6\x52'
        second=b'\x31\x75\xfb' if y<height//2 else b'\xf7\xb0\x23'
        return b'\x00'+(first*(width//2)+second*(width//2) if y%128 else b'\xff'*3*width)
    return (b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',width,height,8,2,0,0,0))+
            chunk(b'IDAT',zlib.compress(b''.join(row(i) for i in range(height))))+chunk(b'IEND',b''))

def pdf(count=64):
    # A visible square, border, page number and unambiguous corner markers.
    objects=[b'<< /Type /Catalog /Pages 2 0 R >>',b'',b'<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>']
    pages=[]
    for n in range(1,count+1):
        w,h,rotation=[(420,640,0),(640,360,0),(420,640,90),(440,440,0)][(n-1)%4]
        number=len(objects)+1
        pages.append(f'{number} 0 R')
        content=(f'0.1 0.2 0.4 RG 3 w 4 4 {w-8} {h-8} re S '
            f'0.1 0.5 0.9 rg {w/2-70} {h/2-70} 140 140 re f '
            f'0 0 0 rg BT /F 22 Tf 22 {h-40} Td (TOP   /   MyFm   {n} of {count}) Tj ET '
            f'BT /F 16 Tf 22 22 Td (BOTTOM) Tj ET\n').encode()
        objects.extend([(f'<< /Type /Page /Parent 2 0 R /MediaBox [0 0 {w} {h}] /Rotate {rotation} '
            f'/Resources << /Font << /F 3 0 R >> >> /Contents {number+1} 0 R >>').encode(),
            f'<< /Length {len(content)} >>\nstream\n'.encode()+content+b'endstream'])
    objects[1]=f'<< /Type /Pages /Count {count} /Kids [{" ".join(pages)}] >>'.encode()
    out=bytearray(b'%PDF-1.4\n')
    offsets=[]
    for i,obj in enumerate(objects,1):
        offsets.append(len(out))
        out+=f'{i} 0 obj\n'.encode()+obj+b'\nendobj\n'
    start=len(out)
    out+=f'xref\n0 {len(objects)+1}\n0000000000 65535 f \n'.encode()
    for off in offsets: out+=f'{off:010d} 00000 n \n'.encode()
    out+=f'trailer << /Size {len(objects)+1} /Root 1 0 R >>\nstartxref\n{start}\n%%EOF\n'.encode()
    return out

if __name__=='__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('output',type=Path)
    folder=parser.parse_args().output
    folder.mkdir(exist_ok=False)
    data={'pages.pdf':pdf(),'asymmetric.pdf':pdf(2),'quadrants.png':png(6144,3072),'broken.pdf':b'%PDF-1.4\n',
          'draft.txt':'MyFm\r\nहिन्दी 🚲\r\n'.encode('utf-8-sig'),
          'wide.txt':b'\xff\xfe'+'A\r\nB\n'.encode('utf-16le'),
          'invalid.txt':b'\xc3\x28','large.txt':b'x'*1048577}
    for name,value in data.items():
        (folder/name).write_bytes(value)
        print(hashlib.sha256(value).hexdigest(),name)

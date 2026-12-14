from pathlib import Path
import struct,sys,zlib
f=Path(sys.argv[1])
(f/'walk').mkdir()
for i in ('a','b','c'):
    (f/'walk'/f'{i}.txt').write_text(f'{i.upper()} positive walkthrough marker\n'*4)
(f/'no-permission.txt').write_text('no read permissions\n')
(f/'no-permission.txt').chmod(0)
(f/'broken.pdf').write_text('%PDF-1.4\nbroken fixture')
(f/'unknown.zzz').write_bytes(b'\0'*31+b'unknown test fixture')
(f/'story.md').write_text('# Preview Markdown\n- **Hello**\n')
(f/'table.csv').write_text('Flavor,Count\nLime,12\nRose,25\n')
(f/'code.py').write_text('def screenshot_demo():\n    return 1234\n')
(f/'binary.txt').write_bytes(b'\x00\x01\x02')
d=[None,b'<</Type /Catalog /Pages 2 0 R>>',b'<</Type /Pages /Count 2 /Kids [3 0 R 4 0 R]>>']
for i,h in ((5,600),(6,300)):
    d.append(f'<</Type /Page /Parent 2 0 R /MediaBox [0 0 500 {h}] /Contents {i} 0 R /Resources <</Font <</F 7 0 R>>>>>>'.encode())
for i,h,n in ((1,600,'PAGE ONE'),(2,300,'PAGE TWO')):
    color='1 0 0' if i==1 else '0 0.2 1'
    s=f'{color} rg 45 45 410 {h-90} re f 1 1 1 rg BT /F 36 Tf 120 {h//2} Td ({n}) Tj ET'.encode()
    d.append(f'<</Length {len(s)}>>\nstream\n'.encode()+s+b'\nendstream')
d.append(b'<</Type /Font /Subtype /Type1 /BaseFont /Helvetica>>')
out=b'%PDF-1.4\n'; offs=[0]
for i,o in enumerate(d[1:],1):
    offs.append(len(out)); out+=f'{i} 0 obj\n'.encode()+o+b'\nendobj\n'
xref=len(out); out+=f'xref\n0 {len(d)}\n0000000000 65535 f \n'.encode()
out+=b''.join(f'{off:010d} 00000 n \n'.encode() for off in offs[1:])
out+=f'trailer\n<</Size {len(d)} /Root 1 0 R>>\nstartxref\n{xref}\n%%EOF\n'.encode()
(f/'sample.pdf').write_bytes(out)

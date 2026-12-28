#!/usr/bin/env python3
"""
Downloads selected MPI Sintel clips (final RGB PNG + optical flow .flo + depth .dpt)
using HTTP Range requests directly from the official Max Planck Institute archives
into %LOCALAPPDATA%\\RDNA3-MLFG\\bench_datasets\\sintel\\ without downloading the full
7.2 GB zips or storing any binary dataset files inside the git repository.
"""
import os, io, zipfile, urllib.request

class HttpFile(io.RawIOBase):
    def __init__(self, url):
        self.url = url
        req = urllib.request.Request(url, method='HEAD')
        with urllib.request.urlopen(req, timeout=30) as r:
            self.size = int(r.headers['Content-Length'])
        self.pos = 0
    def readable(self): return True
    def seekable(self): return True
    def tell(self): return self.pos
    def seek(self, off, whence=0):
        if whence == 0: self.pos = off
        elif whence == 1: self.pos += off
        elif whence == 2: self.pos = self.size + off
        return self.pos
    def read(self, n=-1):
        if n < 0: n = self.size - self.pos
        if n == 0 or self.pos >= self.size: return b''
        end = min(self.pos + n - 1, self.size - 1)
        req = urllib.request.Request(self.url, headers={'Range': f'bytes={self.pos}-{end}'})
        with urllib.request.urlopen(req, timeout=60) as r:
            data = r.read()
        self.pos += len(data)
        return data

def main():
    out_root = os.path.join(os.environ['LOCALAPPDATA'], 'RDNA3-MLFG', 'bench_datasets', 'sintel')
    scenes = ['alley_2', 'market_6']
    max_frame = 25

    sources = [
        ('http://files.is.tue.mpg.de/sintel/MPI-Sintel-complete.zip', {'final', 'flow'}),
        ('http://files.is.tue.mpg.de/jwulff/sintel/MPI-Sintel-depth-training-20150305.zip', {'depth'}),
    ]

    for url, kinds in sources:
        print(f'Opening remote zip: {url}', flush=True)
        zf = zipfile.ZipFile(HttpFile(url))
        want = []
        for info in zf.infolist():
            parts = info.filename.split('/')
            if len(parts) == 4 and parts[0] == 'training' and parts[1] in kinds and parts[2] in scenes:
                fname = parts[3]
                if fname.startswith('frame_'):
                    try:
                        idx = int(fname[6:10])
                    except ValueError:
                        continue
                    if 1 <= idx <= max_frame:
                        want.append((info, os.path.join(out_root, parts[2], parts[1], fname)))
        print(f'  Downloading {len(want)} files...', flush=True)
        done = 0
        for info, dst in want:
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            if os.path.exists(dst) and os.path.getsize(dst) == info.file_size:
                done += 1
                continue
            data = zf.read(info)
            with open(dst, 'wb') as f:
                f.write(data)
            done += 1
            if done % 20 == 0 or done == len(want):
                print(f'    {done}/{len(want)} ({dst})', flush=True)

    print('SINTEL DOWNLOAD COMPLETE:', out_root, flush=True)

if __name__ == '__main__':
    main()

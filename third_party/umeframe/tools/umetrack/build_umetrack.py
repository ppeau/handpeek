#!/usr/bin/env python3
"""Builds UmeTrack's tracking models on this PC, from Meta's public UmeTrack release (CC BY-NC 4.0: we never ship the
weights; each user's PC fetches them from Meta's GitHub). Run for you by the release installer (fht_install.py).

  build_umetrack.py --work DIR --stage DIR [--umetrack DIR]

Downloads (kept in --work, so a second run is quick):
  UmeTrack at commit e263ec0 (code + pretrained_weights.torch, ~20 MB)
  one sample recording from UmeTrack_data (user_19/recording_00, ~85 MB): the crops the 8-bit models are calibrated on
Then: ONNX export (export_onnx.py), calibration crops (onnx_run.py), 8-bit models (quantize.py) and the hand skeleton
(export_hand_model.py). --stage gets umetrack_{1view,2view,scale}{,_int8}.onnx, umetrack_hand_model.json and LICENSE.
--umetrack DIR: use a UmeTrack checkout you already have (with UmeTrack_data) instead of downloading.

Needs torch, onnx, onnxruntime, av, opencv-python-headless, scipy, numpy (requirements.txt).
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import urllib.request
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
COMMIT = 'e263ec0844abf73457468a050a75853444d33d69'
DATA_COMMIT = '355df534a1c761ac416427925485b311f22ce50e'  # the UmeTrack_data submodule at that commit
REC = 'raw_data/real/separate_hand/testing/user_19/recording_00'
DOWNLOADS = {  # name in the UmeTrack folder -> (url, sha256)
    'zip': (f'https://github.com/facebookresearch/UmeTrack/archive/{COMMIT}.zip', None),
    f'UmeTrack_data/{REC}.json': (f'https://raw.githubusercontent.com/facebookresearch/UmeTrack_data/{DATA_COMMIT}/{REC}.json',
                                  '45329893f3c1fa22d99e1ceaf3ffa5c60cdbbe1179d9a2d1b7058017d23c5376'),
    f'UmeTrack_data/{REC}.mp4': (f'https://media.githubusercontent.com/media/facebookresearch/UmeTrack_data/{DATA_COMMIT}/{REC}.mp4',
                                 '8df9d21e1843902a6bceb1750e177bd272aaec9a9cf8968363e6cfac7dd1bc3c'),
}
INPUTS = {  # checked after the zip is unpacked
    'pretrained_models/pretrained_weights.torch': '72eab0ea2c5c4518188ede4cf62e98f62eb1e4ef13628c0f20ad3fc56d1bf18d',
    'dataset/generic_hand_model.json': '2eb8029a8e1cedc2cf5b40c14c0955e2004277024df3c6304ce0bb74106a7c31',
    'LICENSE': '336255dc30193e8e15d689d9481bb05673d89055718f3a96923a7ffb99adbbaf',
}
# What the tested build wrote (the exact versions in requirements.txt; third_party/umetrack/README.md). Batch norms are
# folded in numpy (export_onnx.py), so Windows and Linux write the same bytes.
TESTED = {
    'umetrack_1view.onnx': '5d669c38544f00cf225d154dca94e9a1ad638030220086f9654358c5ccd6aef2',
    'umetrack_1view_int8.onnx': 'f91d4e2360341af70c7babc2d438b39ba387798a71c6c6147d1a52f4904c7d78',
    'umetrack_2view.onnx': 'd8eedb84c9443bc142fa4e3902c7ce75e4e453c596e5b1c45e59f14dbe99b740',
    'umetrack_2view_int8.onnx': '502fd16ef32c0205a9dc1386daaa5e97879be34c6f1f82eccbac64504899e0b5',
    'umetrack_scale.onnx': '7ae85f39eb045b62c929d4f284f6c96108180643cca84194fd4ccf2f52bf74fe',
    'umetrack_scale_int8.onnx': 'c287b70c02ddfae6a33e44070bc4bc27a308fb78b5b6a6649da48b0d14276b55',
}
HAND = 'umetrack_hand_model.json'  # its own name, so Meta's hand_model.json can sit next to it
CALIB_FRAMES = 300  # crops from the recording's first 300 frames (~600 samples)


def log(msg):
    print('[umetrack] ' + msg, flush=True)


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''):
            h.update(b)
    return h.hexdigest()


def download(url, path, want=None):
    if os.path.isfile(path) and (want is None or sha256(path) == want):
        return
    os.makedirs(os.path.dirname(path), exist_ok=True)
    log(f'downloading {url.split("/")[-1]} from {url.split("/")[2]}')
    tmp = path + '.part'
    with urllib.request.urlopen(urllib.request.Request(url, headers={'User-Agent': 'fht-installer'}), timeout=120) as r, \
            open(tmp, 'wb') as f:
        shutil.copyfileobj(r, f, 1 << 20)
    if want and sha256(tmp) != want:
        os.remove(tmp)
        raise SystemExit(f'{url} isn\'t the file this was tested with (sha256 differs); not using it')
    os.replace(tmp, path)


def fetch(work):
    ume = os.path.join(work, 'UmeTrack')
    if not all(os.path.isfile(os.path.join(ume, n)) and sha256(os.path.join(ume, n)) == h for n, h in INPUTS.items()):
        z = os.path.join(work, f'UmeTrack-{COMMIT[:7]}.zip')
        download(DOWNLOADS['zip'][0], z)
        if os.path.isdir(ume): shutil.rmtree(ume)
        with zipfile.ZipFile(z) as zf:
            top = zf.namelist()[0].split('/')[0]
            zf.extractall(work)
        os.replace(os.path.join(work, top), ume)
        for n, h in INPUTS.items():
            if sha256(os.path.join(ume, n)) != h:
                raise SystemExit(f'UmeTrack\'s {n} isn\'t the tested file (sha256 differs)')
        # Newer PyAV gives the frame rate as a fraction int() can't take; only their log line uses it.
        vp = os.path.join(ume, 'lib', 'tracker', 'video_pose_data.py')
        src = open(vp, encoding='utf-8').read()
        open(vp, 'w', encoding='utf-8').write(src.replace('{int(stream.average_rate)} fps', '{float(stream.average_rate or 0)} fps'))
    for n, (url, h) in DOWNLOADS.items():
        if n != 'zip': download(url, os.path.join(ume, n), h)
    return ume


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('--work', required=True, help='downloads and build files (kept for a quicker rerun)')
    ap.add_argument('--stage', required=True, help='where the finished files go')
    ap.add_argument('--umetrack', help='an existing UmeTrack checkout with UmeTrack_data (skips the downloads)')
    a = ap.parse_args()
    work = os.path.abspath(a.work)
    stage = os.path.abspath(a.stage)
    os.makedirs(work, exist_ok=True)
    try:
        import truststore  # HTTPS checked like the browser does (Windows' certificate store)
        truststore.inject_into_ssl()
    except ImportError:
        pass

    ume = os.path.abspath(a.umetrack) if a.umetrack else fetch(work)
    shim = os.path.join(work, 'umeshim', 'pytorch3d')  # stands in for pytorch3d (one function of it)
    os.makedirs(shim, exist_ok=True)
    open(os.path.join(shim, '__init__.py'), 'w').close()
    shutil.copy(os.path.join(HERE, 'pytorch3d_shim_transforms.py'), os.path.join(shim, 'transforms.py'))
    onnx_dir = os.path.join(work, 'onnx')
    calib = os.path.join(work, 'ume_calib.pkl')
    env = {**os.environ, 'FHT_UMETRACK': ume, 'FHT_UMESHIM': os.path.dirname(shim), 'FHT_UME_CALIB': calib,
           'PYTHONWARNINGS': os.environ.get('PYTHONWARNINGS', 'ignore')}  # torch's export notes mean nothing here

    def run(script, *args, **extra):
        log(f'{script} {" ".join(args)}'.replace(work, '<work>'))
        if subprocess.run([sys.executable, os.path.join(HERE, script), *args], env={**env, **extra}).returncode:
            raise SystemExit(f'{script} failed (see above)')

    run('export_onnx.py', onnx_dir)
    run('onnx_run.py', str(CALIB_FRAMES), onnx_dir, DUMP=calib)  # also checks the export against PyTorch
    run('quantize.py', onnx_dir, 'backbone')
    run('export_hand_model.py', os.path.join(ume, 'dataset', 'generic_hand_model.json'), os.path.join(onnx_dir, HAND))

    if os.path.isdir(stage): shutil.rmtree(stage)
    os.makedirs(stage)
    differ = []
    for n, h in TESTED.items():
        shutil.copy(os.path.join(onnx_dir, n), os.path.join(stage, n))
        if sha256(os.path.join(stage, n)) != h: differ.append(n)
    shutil.copy(os.path.join(onnx_dir, HAND), os.path.join(stage, HAND))
    shutil.copy(os.path.join(ume, 'LICENSE'), os.path.join(stage, 'LICENSE'))
    if differ:
        import onnx, onnxruntime, torch
        log(f'note: {", ".join(differ)} differ from the tested build (here: torch {torch.__version__}, onnx '
            f'{onnx.__version__}, onnxruntime {onnxruntime.__version__}). Usually only rounding; the check above '
            '(ONNX vs PyTorch) says whether they track the same.')
    else:
        log('all models match the tested build')
    log(f'done: {stage}')


if __name__ == '__main__':
    main()

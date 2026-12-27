"""Run the Studio video smoke in an isolated folder and verify remuxed packets."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('studio', type=Path)
    parser.add_argument('tools', type=Path)
    parser.add_argument('--asio', action='store_true')
    parser.add_argument('--switch', action='store_true')
    args = parser.parse_args()
    root = Path(tempfile.mkdtemp(prefix='mrs-video-'))
    print(root, flush=True)

    def ff(*opts):
        subprocess.run([args.tools / 'ffmpeg.exe', '-v', 'error', *opts],
                       cwd=root, check=True, timeout=30)

    def probe(name, *opts):
        return json.loads(subprocess.check_output(
            [args.tools / 'ffprobe.exe', '-v', 'error', '-of', 'json',
             *opts, name], cwd=root, timeout=30))

    def packets(name):
        return probe(name, '-show_packets', '-select_streams', 'v:0',
                     '-show_data_hash', 'sha256')['packets']

    ff('-f', 'lavfi', '-i', 'testsrc2=s=320x180:r=25:d=6',
       '-f', 'lavfi', '-i', 'sine=d=6:r=48000:f=500',
       '-c:v', 'libopenh264', '-g', '25', '-c:a', 'pcm_s16le', 'test.mov')
    ff('-f', 'lavfi', '-i', 'testsrc2=s=640x360:r=30:d=6',
       '-f', 'lavfi', '-i', 'sine=d=6:r=44100:f=750',
       '-c:v', 'libopenh264', '-g', '30', '-c:a', 'pcm_s16le', 'next.mov')
    ff('-display_rotation', '180', '-i', 'test.mov', '-map', '0', '-c', 'copy', 'rot180.mov')
    ff('-display_rotation', '90', '-i', 'test.mov', '-map', '0', '-c', 'copy', 'rot90.mov')
    ff('-f', 'lavfi', '-i', 'sine=d=6:r=48000:f=1000', '-ac', '2', 'mix.wav')
    source = root / 'test.mov'
    original = hashlib.sha256(source.read_bytes()).digest()
    run = subprocess.run([args.studio.resolve(), '--video-smoke'] + (['--video-switch'] if args.switch else []) + (['--video-asio'] if args.asio else []), cwd=root, timeout=90)
    print((root / 'video-result.txt').read_text(encoding='utf-8-sig'))
    print((root / 'switch.txt').read_text(encoding='utf-8-sig'))
    run.check_returncode()
    if args.switch:
        return
    assert original == hashlib.sha256(source.read_bytes()).digest()
    # At 120 BPM the requested 1.25s start snaps to 1s, End remains 4s.
    expected = [p['data_hash'] for p in packets('test.mov') if 1 <= float(p['pts_time']) < 4]
    for name in ('render.mov', 'render.mp4'):
        streams = probe(name, '-show_streams')['streams']
        assert len(streams) == 3 and streams[0]['codec_name'] == 'h264'
        assert [s['tags']['handler_name'] for s in streams[1:]] == ['MR Studio Mix', 'Camera']
        for s in streams:
            print(name, s['codec_name'], s['start_time'], s['duration'])
            assert abs(float(s['start_time'])) < .001
            assert abs(float(s['duration']) - 3) < .024
        assert all(s['sample_rate'] == '48000' for s in streams[1:])
        assert len(expected) == 75 and [p['data_hash'] for p in packets(name)] == expected
        for i, freq in enumerate((1000, 500)):
            raw = subprocess.check_output([args.tools / 'ffmpeg.exe', '-v', 'error',
                '-i', name, '-map', f'0:a:{i}', '-ac', '1', '-f', 's16le', '-'], cwd=root)
            import array
            samples = array.array('h', raw)[48000:96000]
            crossings = sum(a < 0 <= b for a, b in zip(samples, samples[1:]))
            assert abs(crossings-freq) < 4, (name, i, crossings)
        print(name, 'PASS: 75 identical video packets and two independent audio streams')
    mix = probe('render-mix.mov', '-show_streams')['streams']
    assert len(mix) == 2 and mix[1]['tags']['handler_name'] == 'MR Studio Mix'
    assert [p['data_hash'] for p in packets('render-mix.mov')] == expected
    rotation = lambda name: probe(name, '-show_streams', '-select_streams', 'v:0')['streams'][0]['side_data_list'][0]['rotation']
    assert abs(rotation('render-rot.mov')) == abs(rotation('rot180.mov')) == 180
    assert [p['data_hash'] for p in packets('render-rot.mov')] == expected
    print('Mix only and rotated stream copy PASS')


if __name__ == '__main__':
    main()

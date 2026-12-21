#!/bin/sh
# mp4_test.sh DIR: what ffmpeg finds in the files that DIR/../mp4_test makes. See mp4_test.c.
set -e
cd "$1"
fail() { echo "FAIL mp4: $*"; exit 1; }

for k in "48000 1" "44100 2" "16000 1"; do
    set -- $k
    ffmpeg -v error -y -f lavfi -i "sine=440:r=$1:d=9" -ac $2 -c:a aac -b:a 96k s.aac
    ../mp4_test s.aac s.m4a
    for x in aac m4a; do ffmpeg -v error -xerror -i s.$x -f s16le -y $x.raw; done
    cmp aac.raw m4a.raw
    ffprobe -v error -show_entries stream=sample_rate,channels -of csv=p=0 s.m4a | grep -qx "$1,$2" || fail "it is not $1 Hz, $2 channels"
done
echo "ok   mp4: ffmpeg decodes the same from the M4A files as from the streams"

# a film: 10 s, whose sound is a click each second, which the pictures' times must agree with
ffmpeg -v error -y -f lavfi -i "testsrc2=s=640x360:r=30:d=10" -c:v libx264 -preset ultrafast -g 30 -bf 0 -x264-params aud=1:slices=2 -pix_fmt yuv420p f.h264
ffmpeg -v error -y -f lavfi -i "aevalsrc='if(lt(mod(t\\,1)\\,0.002)\\,0.9\\,0)':s=48000:d=10" -c:a aac -b:a 96k f.aac
ffmpeg -v error -y -i f.h264 -an -f framemd5 a.md5
of() { ffprobe -v error -select_streams $2 -show_entries $3 -of csv=p=0 $1 | head -1; }
click() { ffmpeg -v error -y -i $1 -vn -af "aresample=async=1:first_pts=0" -f s16le -ac 1 -ar 48000 c.raw    # ms of the one near $2 s
    od -An -v -td2 -w2 c.raw | awk -v s=$2 'NR > (s - 0.5) * 48000 && NR < (s + 0.5) * 48000 { v = $1 < 0 ? -$1 : $1; if (v > m) { m = v; at = NR } } END { printf "%d", at / 48 }'; }
for k in "0 0" "90 250" "180 -120" "270 0"; do
    set -- $k
    ../mp4_test film f.h264 f.aac f.mp4 $1 $2
    ffmpeg -v error -xerror -y -noautorotate -i f.mp4 -an -fps_mode passthrough -f framemd5 b.md5
    for x in a b; do grep -v '^#' $x.md5 | sed 's/.*, *//' > $x; done
    cmp a b || fail "turned $1: its pictures are not those that went in"
    r=$(ffprobe -v error -select_streams v -show_entries stream_side_data=rotation -of csv=p=0 f.mp4 | tr -dc '0-9-')
    [ $(( (${r:-0} + $1) % 360 )) = 0 ] || fail "turned $1: ffprobe has $r"
    # 1 in 1000 slow, the pictures are told in the sound's time: 301 of 1/30 s, less a hundredth
    of f.mp4 v stream=duration | awk '{ exit !($1 > 10.015 && $1 < 10.03) }' || fail "$(of f.mp4 v stream=duration) s of pictures"
    for s in 2 8; do
        c=$(click f.mp4 $s) w=$((s * 1000 + $2))
        [ $((c - w)) -ge -4 ] && [ $((c - w)) -le 4 ] || fail "$2 ms late, the click at $s s is at $c ms"
    done
done
# cut off, and with a phone that is full: what is there is right
../mp4_test film f.h264 f.aac f.mp4 0 0 100000
ffmpeg -v error -xerror -y -i f.mp4 -an -fps_mode passthrough -f framemd5 b.md5
grep -v '^#' b.md5 | sed 's/.*, *//' > b
n=$(wc -l < b); [ $n -gt 250 ] && [ $n -lt 300 ] || fail "cut off, it has $n pictures"
head -$n a | cmp - b
ffmpeg -v error -y -f lavfi -i "testsrc2=s=640x360:r=30:d=10,noise=alls=40:allf=t" -c:v libx264 -preset ultrafast -b:v 12M -g 30 -bf 0 -x264-params aud=1 -pix_fmt yuv420p g.h264
../mp4_test film g.h264 f.aac g.mp4 0 0 -1
ffmpeg -v error -xerror -y -i g.mp4 -an -fps_mode passthrough -f framemd5 b.md5
n=$(grep -vc '^#' b.md5); [ $n -gt 100 ] && [ $n -lt 300 ] || fail "with the phone full, it has $n pictures"
echo "ok   mp4: films have the pictures and the sound that went in, at their times, also cut off"

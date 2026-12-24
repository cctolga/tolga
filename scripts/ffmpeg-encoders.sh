# The FFmpeg encoders Tolga Player uses: every decoder stays (it plays almost anything), but of
# the ~190 encoders only these are built (a smaller download). Sourced by build-deps.sh and
# build-ios-deps.sh: FF_ENCODER_OPTS goes on FFmpeg's configure line.
#
# What uses them:
#   aac, alac, eac3, ac3        sound for the TV (HLS, AirPlay, a sound file as M4A)
#   h264/hevc_videotoolbox      HDR converted to SDR for a TV, the still video of a sound file (Mac, iOS)
#   h264/hevc_mf                ... on Windows (Media Foundation)
#   h264/hevc_vaapi             ... on Linux (Intel, AMD)
#   mjpeg, png                  posters, the home screen's pictures, mpv's screenshots ("jpg")
#   rawvideo                    seek previews and pictures read through a pipe (-f rawvideo)
#   wrapped_avframe, pcm_s16le  "-f null -" (decoding measured, nothing written)
#   pcm_f32le, flac             sound read through a pipe; kept small and safe
#   webvtt, subrip, srt, ass,   subtitles for the TV (WebVTT) and converted subtitle files
#   ssa, text, mov_text
# An encoder named here that a platform doesn't have (videotoolbox on Linux) is skipped by
# FFmpeg's configure. Adding one: put it here and build the dependencies again.
FF_ENCODERS=(aac alac eac3 ac3
             h264_videotoolbox hevc_videotoolbox h264_mf hevc_mf h264_vaapi hevc_vaapi
             mjpeg png rawvideo wrapped_avframe pcm_s16le pcm_f32le flac
             webvtt subrip srt ass ssa text mov_text)
FF_ENCODER_OPTS=(--disable-encoders)
for e in "${FF_ENCODERS[@]}"; do FF_ENCODER_OPTS+=(--enable-encoder="$e"); done
# (the build marks: a change here builds FFmpeg again)
FF_MARK=ffmpeg-encoders-1

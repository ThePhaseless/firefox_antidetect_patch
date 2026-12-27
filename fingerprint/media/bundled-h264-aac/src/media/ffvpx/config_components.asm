; Built on Linux x86_64 with the H.264 decoder (StealthConfigH264Aac.h): FFmpeg's h264_chromamc.asm includes this file and
; asks for one decoder, which is not built.
%define CONFIG_RV40_DECODER 0

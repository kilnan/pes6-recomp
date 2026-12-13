# PES6 in finestra sul PC Windows: il nostro renderer in 16:9, audio, joypad (Xbox cablato via XInput) e tastiera.
# Uso:  powershell -ExecutionPolicy Bypass -File C:\pes6\gioca.ps1      (aggiungi -Classico per l'immagine originale 4:3,
#       -Scala 1..4 per la risoluzione interna: 1 = 910x512, 2 = 1820x1024, predefinita)
# In gioco: F11 = schermo intero (il monitor passa a 1920x1080), F11 di nuovo = finestra.
param([switch]$Classico, [int]$Scala = 2)
$cfg = @('PS2X_GS_BACKEND=hw','PES6_GS_RENDERER=fast','PS2X_VU1_THREAD=1','PS2X_VU1_MODE=fast',
         'PS2X_VU1_AOT=C:\pes6\work\win\vu1aot\vu1_aot.dll','PES6_IOP_AUDIO_AOT=1','PES6_IOP_MODULES=min',
         'PES6_NATIVE=all','PES6_NATIVE_SKIN=all','PES6_NATIVE_GPU=all','PS2X_KEYMAP=pes')
if (-not $Classico) { $cfg += @('PES6_RENDERER=own:players:msaa:scene','PES6_OWN_TARGET=1','PES6_WIDE=1',"PES6_SCENE_SCALE=$Scala") }
& 'C:\Program Files\Git\bin\bash.exe' /c/pes6/work/win/run.sh window @cfg

Brutally RealRTCW VR launcher (Brutally RealRTCW VR.exe)

Build with MinGW-w64 (tested with x86_64-w64-mingw32-gcc 13, Ubuntu's gcc-mingw-w64):

  x86_64-w64-mingw32-windres launcher.rc -O coff -o launcher.res.o
  x86_64-w64-mingw32-g++ -std=c++17 -O2 -municode -mwindows -o "Brutally RealRTCW VR.exe" \
      launcher.cpp launcher.res.o -lgdiplus -lshlwapi -lwinmm -lole32 -ladvapi32 -lshell32 \
      -luser32 -lgdi32 -static -s

res/ holds RealRTCW's own menu art, cropped and resized from its pk3s:
  bg.jpg        ui/assets/realrtcw_background.jpg (z_zrealrtcw_ui.pk3)
  ls_*.jpg      levelshots/ui_*.jpg (z_zrealrtcw_ui.pk3)
  logo.png      ui/assets/realrtcw_logo.png (z_realrtcw_localization.pk3)
  bar.png       the highlight bar of ui/assets/realrtcw_main_newgame.png, with the word PLAY
                covered by a strip of the same bar
  eelogo.png    ui/assets/logo.tga (EE/ee_menu_hd.pk3)
  emblem.png    the skull emblem of ui/assets/backscreen.jpg (also icon.ico)
  font.png/.dat fonts/fontImage_0_24.tga rows 112-647 and fonts/fontImage_24.dat
                (z_realrtcw_localization.pk3)
The menu music is not built in: the launcher reads sound/music/l_theme.wav from the player's
own RealRTCW\Main pk3s at run time.

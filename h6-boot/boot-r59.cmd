echo R59: AGS from SD
mmc dev 0
setexpr.l r59mk *0x0700010c
if test "${r59mk}" = "52353931"; then
 echo R59: previous run ended in a reset - saving trace first
 mw.l 0x4dd00000 0 0x80
 cp.l 0x07000100 0x4dd00000 8
 fatwrite mmc 0:1 0x4dd00000 R59RTC.BIN 0x200
 mw.l 0x0700010c 0 1
fi
if fatload mmc 0:1 0x4d000000 H6VID53.BIN; then
 go 0x4d000000 r
 sleep 2
 go 0x4d000000 b
 sleep 1
 fatload mmc 0:1 0x4b000000 SPLASH53.RAW
 sleep 2
fi
if fatload mmc 0:1 0x40080000 H6EMU59.IMG; then
 if fatload mmc 0:1 0x4fa00000 sun50i-h6-tanix-tx6.dtb; then
  if fatload mmc 0:1 0x48000000 AGSMEDIA.BIN; then
   setenv h6size ${filesize}
   mw.l 0x07000110 0 4
   mw.l 0x0700010c 0x52353931 1
   mw.l 0x07020410 0x14af
   mw.l 0x07020418 0xb0
   mw.l 0x07020414 0x1
   mw.l 0x07020418 0xb1
   booti 0x40080000 0x48000000:${h6size} 0x4fa00000
   mw.l 0x07020418 0x0
   mw.l 0x0700010c 0 1
   echo R59: booti RETURNED
  fi
 fi
fi

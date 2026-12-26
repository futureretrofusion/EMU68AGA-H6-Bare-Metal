| SPDX-License-Identifier: GPL-2.0-or-later
| VideoCore.card for Allwinner H6: Picasso96 board driver that lives in the boot ROM.
| It keeps the name AGS asks for; the board memory and the register block belong to h6_rtg.c.
| Hook behaviour follows VideoCore.card by Michal Schulz (GPL-2.0).
	.equ	VRAM,0x60000000
	.equ	SH,0x61FF0000		| register block: see struct in h6_rtg.c
	.equ	S_MAGIC,SH
	.equ	S_ENABLE,SH+4
	.equ	S_ADDR,SH+8
	.equ	S_WIDTH,SH+12		| pixels per row in memory
	.equ	S_FORMAT,SH+16
	.equ	S_MODEW,SH+20
	.equ	S_MODEH,SH+24
	.equ	S_MODEF,SH+28
	.equ	S_X,SH+32
	.equ	S_Y,SH+36
	.equ	S_SPRON,SH+40
	.equ	S_SPRX,SH+44
	.equ	S_SPRY,SH+48
	.equ	S_SPRH,SH+52
	.equ	S_SPRF,SH+56
	.equ	S_SPRSEQ,SH+60
	.equ	S_SPRCOL,SH+64
	.equ	S_VBL,SH+80
	.equ	S_CLUTSEQ,SH+84
	.equ	S_IMAGE,SH+0x100
	.equ	S_CLUT,SH+0x800
	.equ	BI_FUNCS,274
	.balign	4
rtgtag:	.word	0x4afc
	.long	rtgtag,rtgend
	.byte	1,1,9,0			| COLDSTART, version, NT_LIBRARY, priority
	.long	cardname,cardid,cardinit
cardname:.asciz	"VideoCore.card"
cardid:	.asciz	"$VER: VideoCore.card 1.6 (23.12.2026) Allwinner H6\r\n"
board:	.asciz	"VideoCore"
	.balign	4
cardvec:.long	copen,cclose,cnull,cnull,findcard,initcard,-1

cardinit:movem.l %d2/%a2/%a6,-(%sp)
	moveq	#0,%d0
	cmp.l	#0x48365643,S_MAGIC	| 'H6VC'
	bne.s	1f
	move.l	4.w,%a6
	lea	cardvec(%pc),%a0
	sub.l	%a1,%a1
	sub.l	%a2,%a2
	moveq	#36,%d0
	moveq	#0,%d1
	jsr	-84(%a6)		| MakeLibrary
	tst.l	%d0
	beq.s	1f
	move.l	%d0,%a1
	move.l	%d0,%d2
	move.b	#9,8(%a1)		| NT_LIBRARY
	lea	cardname(%pc),%a0
	move.l	%a0,10(%a1)
	move.b	#6,14(%a1)		| LIBF_CHANGED|LIBF_SUMUSED
	move.w	#1,20(%a1)
	move.w	#6,22(%a1)
	lea	cardid(%pc),%a0
	move.l	%a0,24(%a1)
	jsr	-396(%a6)		| AddLibrary
	move.l	%d2,%d0
1:	movem.l	(%sp)+,%d2/%a2/%a6
	rts
copen:	addq.w	#1,32(%a6)
	move.l	%a6,%d0
	rts
cclose:	subq.w	#1,32(%a6)
cnull:	moveq	#0,%d0
	rts

| a0 = BoardInfo in every call below
findcard:cmp.l	#0x48365643,S_MAGIC
	bne.s	cnull
	clr.l	(%a0)
	move.l	#VRAM,4(%a0)
	move.l	#SH-VRAM,12(%a0)
	moveq	#1,%d0
	rts

initcard:movem.l %d2/%a2-%a3,-(%sp)
	move.l	%a6,52(%a0)		| CardBase
	move.l	4.w,60(%a0)		| ExecBase
	lea	board(%pc),%a1
	move.l	%a1,16(%a0)
	moveq	#14,%d0
	move.l	%d0,170(%a0)		| BT_uaegfx, as VideoCore.card's VC4_LEGACY_ID: AGS stores its modes under it
	moveq	#12,%d0
	move.l	%d0,174(%a0)
	moveq	#9,%d0
	move.l	%d0,178(%a0)
	move.w	#8,184(%a0)
	move.l	186(%a0),%d0
	or.l	#0x04000001,%d0		| GRANTDIRECTACCESS | HARDWARESPRITE
	move.l	%d0,186(%a0)
	clr.w	190(%a0)
	move.w	#0x3ffe,200(%a0)	| every chunky and direct colour format
	lea	202(%a0),%a1
	moveq	#9,%d0
1:	move.w	#8192,(%a1)+		| MaxHorValue, MaxVerValue
	dbra	%d0,1b
	moveq	#4,%d0
2:	move.w	#1920,(%a1)+
	dbra	%d0,2b
	moveq	#4,%d0
3:	move.w	#1200,(%a1)+
	dbra	%d0,3b
	move.l	#150000000,250(%a0)
	lea	254(%a0),%a1
	moveq	#4,%d0
	moveq	#1,%d1
4:	move.l	%d1,(%a1)+
	dbra	%d0,4b
	lea	hooks(%pc),%a2
5:	move.l	(%a2)+,%d0
	bmi.s	6f
	move.l	(%a2)+,BI_FUNCS(%a0,%d0.l*4)
	bra.s	5b
6:	moveq	#1,%d0
	movem.l	(%sp)+,%d2/%a2-%a3
	rts
	.balign	4
hooks:	.long	2,setswitch, 3,setcolors, 4,nothing, 5,setgc, 6,setpanning, 7,bytesperrow
	.long	8,calcmem, 9,compatible, 10,setdisplay, 11,resolveclock, 12,getclock
	.long	13,nothing, 14,nothing, 15,nothing, 16,nothing, 17,nothing, 18,waitvsync
	.long	54,vbeam, 61,setsprite, 62,spritepos, 63,spriteimage, 64,spritecolor
	.long	-1

nothing:rts
setdisplay:moveq #1,%d0
	rts
compatible:moveq #-1,%d0
	rts
calcmem:move.l	%a1,%d0
	rts
setswitch:move.l S_ENABLE,%d1
	tst.w	%d0
	sne	%d0
	neg.b	%d0
	and.l	#1,%d0
	move.l	%d0,S_ENABLE
	move.l	%d1,%d0
	rts
setgc:	move.l	%a1,558(%a0)		| ModeInfo
	move.w	%d0,572(%a0)		| Border
	moveq	#0,%d0
	move.w	18(%a1),%d0
	move.l	%d0,S_MODEW
	move.w	20(%a1),%d0
	move.l	%d0,S_MODEH
	moveq	#0,%d0
	move.b	23(%a1),%d0
	move.l	%d0,S_MODEF
	rts
setpanning:move.w %d1,566(%a0)
	move.w	%d2,568(%a0)
	and.l	#0xffff,%d0
	move.l	%d0,S_WIDTH
	ext.l	%d1
	move.l	%d1,S_X
	move.w	%d2,%d1
	ext.l	%d1
	move.l	%d1,S_Y
	move.l	%d7,S_FORMAT
	move.l	%a1,S_ADDR
	rts
| d0.w width, d7 format
bytesperrow:and.l #0xffff,%d0
	cmp.l	#13,%d7
	bhi.s	9f
	move.b	bpp(%pc,%d7.l),%d1
	ext.w	%d1
	beq.s	9f
	mulu.w	%d1,%d0
	rts
9:	move.l	#128,%d0
	rts
bpp:	.byte	0,1,3,3,2,2,4,4,4,4,2,2,2,2
	.balign	2
getclock:bsr.s	clock
	rts
resolveclock:bsr.s clock
	move.l	%d0,44(%a1)
	clr.b	42(%a1)
	move.b	#1,43(%a1)
	moveq	#0,%d0
	rts
clock:	move.w	24(%a1),%d0
	mulu.w	34(%a1),%d0
	mulu.l	#60,%d0
	btst	#2,23(%a1)		| GMB_DOUBLESCAN
	beq.s	1f
	add.l	%d0,%d0
1:	rts
| d0.w first, d1.w count
setcolors:movem.l %d2/%a2,-(%sp)
	and.l	#0xffff,%d0
	and.l	#0xffff,%d1
	lea	S_CLUT,%a2
	lea	(%a2,%d0.l*4),%a2
	lea	578(%a0,%d0.l*2),%a1
	add.l	%d0,%a1
	add.l	%d1,%d0
	cmp.l	#256,%d0
	bhi.s	3f
	bra.s	2f
1:	moveq	#0,%d2
	move.b	(%a1)+,%d2
	lsl.l	#8,%d2
	move.b	(%a1)+,%d2
	lsl.l	#8,%d2
	move.b	(%a1)+,%d2
	move.l	%d2,(%a2)+
2:	subq.l	#1,%d1
	bpl.s	1b
	addq.l	#1,S_CLUTSEQ
3:	movem.l	(%sp)+,%d2/%a2
	rts
waitvsync:move.l %d2,-(%sp)
	move.l	#20000000,%d2		| never hang if the video core is busy
	move.l	S_VBL,%d0
1:	cmp.l	S_VBL,%d0
	bne.s	2f
	subq.l	#1,%d2
	bne.s	1b
2:	move.l	(%sp)+,%d2
	rts
vbeam:	move.l	0xdff004,%d0
	lsr.l	#8,%d0
	and.l	#0x1ff,%d0
	lsl.l	#2,%d0
	rts
setsprite:tst.w	%d0
	sne	%d0
	neg.b	%d0
	and.l	#1,%d0
	move.l	%d0,S_SPRON
	moveq	#1,%d0
	rts
spritepos:ext.l	%d0
	move.l	%d0,S_SPRX
	ext.l	%d1
	move.l	%d1,S_SPRY
	rts
spriteimage:move.l %a2,-(%sp)
	move.l	1390(%a0),%d0
	beq.s	3f
	move.l	%d0,%a1
	lea	S_IMAGE,%a2
	moveq	#0,%d0
	move.b	1387(%a0),%d0
	move.l	%d0,S_SPRH
	move.l	186(%a0),%d1
	move.l	%d1,S_SPRF
	addq.l	#4,%a1
	btst	#16,%d1			| BIB_HIRESSPRITE: 32 pixels, two longs a line
	beq.s	1f
	addq.l	#4,%a1
	add.l	%d0,%d0
1:	cmp.l	#96,%d0
	bls.s	2f
	moveq	#96,%d0
2:	subq.l	#1,%d0
	bmi.s	3f
	move.l	(%a1)+,(%a2)+
	bra.s	2b
3:	addq.l	#1,S_SPRSEQ
	move.l	(%sp)+,%a2
	rts
| d0 index, d1 red, d2 green, d3 blue
spritecolor:and.l #0xff,%d0
	cmp.l	#3,%d0
	bcc.s	1f
	lea	S_SPRCOL,%a1
	lea	(%a1,%d0.l*4),%a1
	moveq	#0,%d0
	move.b	%d1,%d0
	lsl.l	#8,%d0
	move.b	%d2,%d0
	lsl.l	#8,%d0
	move.b	%d3,%d0
	move.l	%d0,(%a1)
	addq.l	#1,S_SPRSEQ
1:	rts
	.balign	4
rtgend:

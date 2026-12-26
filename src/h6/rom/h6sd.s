| SPDX-License-Identifier: GPL-2.0-or-later
| h6sd.device: boot-time disk for Emu68 on Allwinner H6. Kickstart finds the ROM tag at
| $F00000. ARM code does the sector work; this side registers the device, installs the
| file system from the RDB and adds the partitions to the boot list.
| Mailbox idea follows FRF usbmass.device.
	.text
	.equ	MB,0xEF0000		| +0 magic  +4 W ioreq  +8 R state  +12 R fs bytes  +16 W fs addr  +20 R seglist
	.equ	PARTS,0xF08000		| long count, then 0x200-byte records from PARTS+0x100
	.equ	SEM,40			| device data: SignalSemaphore, then a unit with a message port
	.equ	SEMP,36			| -> the one semaphore both device names share
	.equ	UNIT,96			| +36 = 0: Amiga partition
	.equ	WHOLE,144		| +36 = 1: whole card
	.equ	DEVSZ,192
base:	.long	0x48364844
	.balign	4
romtag:	.word	0x4afc
	.long	romtag,romend
	.byte	1,1,3,5			| COLDSTART, version, NT_DEVICE, priority
	.long	devname,idstr,init
devname:.asciz	"h6sd.device"
idstr:	.asciz	"h6sd.device 1.0 (22.12.2026)\r\n"
piname:	.asciz	"brcm-sdhc.device"
expname:.asciz	"expansion.library"
dosname:.asciz	"dos.library"
	.balign	4
diag:	.byte	0x90,0			| DAC_WORDWIDE|DAC_CONFIGTIME
	.word	diagend-diag,0,boot-diag,0,0,0
boot:	lea	dosname(%pc),%a1
	jsr	-96(%a6)		| FindResident
	tst.l	%d0
	beq.s	1f
	move.l	%d0,%a0
	move.l	22(%a0),%a0
	jsr	(%a0)
1:	rts
diagend:
	.balign	4
vecs:	.long	open,close,null,null,beginio,abortio,-1
pivecs:	.long	piopen,close,null,null,beginio,abortio,-1

init:	movem.l	%d2-%d7/%a2-%a6,-(%sp)
	moveq	#0,%d7
	move.l	4.w,%a6
	cmp.l	#0x48364844,MB
	bne	idone
	lea	vecs(%pc),%a0
	lea	devname(%pc),%a3
	bsr	mkdev
	move.l	%d0,%d7
	beq	idone
	move.l	%d0,%a4
	lea	SEM(%a4),%a0
	move.l	%a0,SEMP(%a4)
	jsr	-558(%a6)		| InitSemaphore
	| AGS mounts its FAT32 partition through the Pi driver name: unit 0 = card, 1 = Amiga
	lea	pivecs(%pc),%a0
	lea	piname(%pc),%a3
	bsr	mkdev
	tst.l	%d0
	beq.s	1f
	move.l	%d0,%a0
	move.l	SEMP(%a4),SEMP(%a0)
1:
	| file system
	moveq	#0,%d6
	move.l	MB+12,%d0
	beq.s	1f
	moveq	#1,%d1			| MEMF_PUBLIC
	jsr	-198(%a6)
	tst.l	%d0
	beq.s	1f
	move.l	%d0,MB+16
	jsr	-636(%a6)		| CacheClearU
	move.l	MB+20,%d6
1:	lea	expname(%pc),%a1
	moveq	#36,%d0
	jsr	-552(%a6)		| OpenLibrary
	tst.l	%d0
	beq	idone
	move.l	%d0,%a6
	jsr	-48(%a6)		| AllocConfigDev
	move.l	%d0,%a3
	tst.l	%d0
	beq	idone
	move.b	#0xd1,16(%a3)		| ERT_ZORROII|ERTF_DIAGVALID
	move.w	#0x6d73,20(%a3)
	lea	diag(%pc),%a0
	move.l	%a0,28(%a3)		| er_Reserved0c..0f -> DiagArea
	lea	base(%pc),%a0
	move.l	%a0,32(%a3)
	move.l	PARTS,%d5
	lea	PARTS+0x100,%a4
ploop:	subq.l	#1,%d5
	bmi.s	idone
	move.l	%a4,%a0
	jsr	-144(%a6)		| MakeDosNode
	tst.l	%d0
	beq.s	pnext
	move.l	%d0,%a0
	tst.l	0x88(%a4)
	beq.s	1f
	move.l	%d6,32(%a0)		| dn_SegList
	move.l	0x94(%a4),36(%a0)	| dn_GlobalVec
1:	move.l	0x8c(%a4),20(%a0)	| dn_StackSize
	move.l	0x90(%a4),24(%a0)	| dn_Priority
	move.l	0x80(%a4),%d0
	move.l	0x84(%a4),%d1
	move.l	%a3,%a1
	jsr	-36(%a6)		| AddBootNode
pnext:	lea	0x200(%a4),%a4
	bra.s	ploop
idone:	move.l	%d7,%d0
	movem.l	(%sp)+,%d2-%d7/%a2-%a6
	rts

mkdev:	movem.l	%a2/%a5,-(%sp)
	sub.l	%a1,%a1
	sub.l	%a2,%a2
	move.l	#DEVSZ,%d0
	moveq	#0,%d1
	jsr	-84(%a6)		| MakeLibrary
	tst.l	%d0
	beq.s	9f
	move.l	%d0,%a5
	move.b	#3,8(%a5)		| NT_DEVICE
	move.l	%a3,10(%a5)
	move.b	#6,14(%a5)		| LIBF_CHANGED|LIBF_SUMUSED
	move.w	#1,20(%a5)
	lea	idstr(%pc),%a0
	move.l	%a0,24(%a5)
	lea	UNIT(%a5),%a1
	bsr.s	mkunit
	lea	WHOLE(%a5),%a1
	bsr.s	mkunit
	moveq	#1,%d0
	move.l	%d0,WHOLE+36(%a5)
	move.l	%a5,%a1
	jsr	-432(%a6)		| AddDevice
	move.l	%a5,%d0
9:	movem.l	(%sp)+,%a2/%a5
	rts
mkunit:	lea	20(%a1),%a0		| empty message list
	move.l	%a0,(%a0)
	addq.l	#4,(%a0)
	clr.l	4(%a0)
	move.l	%a0,8(%a0)
	move.b	#4,8(%a1)
	move.b	#2,14(%a1)		| PA_IGNORE
	rts

null:	moveq	#0,%d0
	rts
piopen:	cmp.l	#1,%d0
	beq.s	opamiga
	tst.l	%d0
	bne.s	opfail
	lea	WHOLE(%a6),%a0
	bra.s	opok
open:	tst.l	%d0
	bne.s	opfail
opamiga:lea	UNIT(%a6),%a0
opok:	addq.w	#1,32(%a6)
	move.l	%a0,24(%a1)
	clr.b	31(%a1)
	move.b	#7,8(%a1)
	moveq	#0,%d0
	rts
opfail:	moveq	#-1,%d0
	move.b	%d0,31(%a1)
	move.l	%d0,20(%a1)
	rts
close:	moveq	#-1,%d0
	move.l	%d0,20(%a1)
	move.l	%d0,24(%a1)
	subq.w	#1,32(%a6)
	moveq	#0,%d0
	rts
abortio:moveq	#-3,%d0
	rts
beginio:movem.l	%d2/%a2-%a3/%a5-%a6,-(%sp)
	move.l	%a1,%a2
	move.l	%a6,%a5
	move.b	#5,8(%a2)		| NT_MESSAGE
	move.l	4.w,%a6
	move.l	SEMP(%a5),%a0
	jsr	-564(%a6)		| ObtainSemaphore
	move.l	%a2,MB+4
1:	move.l	MB+8,%d2
	cmp.l	#1,%d2
	bne.s	3f
	moveq	#63,%d0			| interrupts and other tasks run while ARM works
2:	dbra	%d0,2b
	bra.s	1b
3:	move.l	SEMP(%a5),%a0
	jsr	-570(%a6)		| ReleaseSemaphore
	tst.l	%d2
	bne.s	4f			| 2 = keep the request (change interrupt)
	btst	#0,30(%a2)
	bne.s	5f
	move.l	%a2,%a1
	jsr	-378(%a6)		| ReplyMsg
	bra.s	5f
4:	bclr	#0,30(%a2)
5:	movem.l	(%sp)+,%d2/%a2-%a3/%a5-%a6
	rts
	.balign	4
romend:
	.include "h6rtg.s"

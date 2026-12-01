; Resident tag shared by a314pic.datatype and a314anim.datatype. The names and
; the init table come from the class's C file and library.c.

		XDEF	_romtag
		XREF	_library_name
		XREF	_id_string
		XREF	_auto_init_tables

RTC_MATCHWORD:	equ	$4afc
RTF_AUTOINIT:	equ	(1<<7)
NT_LIBRARY:	equ	9
VERSION:	equ	40
PRIORITY:	equ	0

		section	code,code

		; Running the file as a program does nothing.
		moveq	#-1,d0
		rts

_romtag:
		dc.w	RTC_MATCHWORD
		dc.l	_romtag
		dc.l	endcode
		dc.b	RTF_AUTOINIT
		dc.b	VERSION
		dc.b	NT_LIBRARY
		dc.b	PRIORITY
		dc.l	_library_name
		dc.l	_id_string
		dc.l	_auto_init_tables
endcode:

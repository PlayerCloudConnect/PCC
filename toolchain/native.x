/* PCC's NATIVE linker script: the SDK's payload script plus one segment.
 *
 * WHAT WAS MEASURED
 * -----------------
 * prospero-lld forces the SDK's payload script on every link unless it sees
 * a bare -T, and that script declares exactly four segments: ph_text,
 * ph_rodata, ph_data, ph_dyn. Right for a payload, which elfldr maps by hand.
 *
 * The three native apps installed on this console were pulled off it and
 * measured. All three carry the same fourteen segments, and the one that is
 * Sony-specific and that PCC had no way to produce is PT_SCE_PROCPARAM.
 * In two of the three it is 96 bytes of zeros, so what the loader wants is
 * the segment's presence, not its contents. Three native launches of PCC
 * died before main() with CE-107750-0 and not one of PCC's own
 * notifications - a binary the loader declined, before any of our code ran.
 *
 * PT_SCE_PROCPARAM appears nowhere in the SDK outside the install_app
 * sample's own eboot.x, so there was never a flag for this. Linking with no
 * script at all was tried first: ld.lld's default layout gives back
 * PT_GNU_RELRO and PT_GNU_EH_FRAME but no PROCPARAM, and adds PT_PHDR and
 * PT_GNU_STACK, which none of the three working apps have. So the default is
 * not what built them either, and this script is the smaller change: the
 * payload layout that already links, plus the one segment that was missing.
 *
 * Used only by the native build. The payload passes no -T and is untouched:
 *
 *   make                        -> payload, four segments, for websrv
 *   make ELF=pcc-native.elf PS5_KERNEL=-lkernel PS5_LDSCRIPT=toolchain/native.x
 */
/* Copyright (C) 2024 John Törnblom

This program is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License as published by the
Free Software Foundation; either version 3, or (at your option) any
later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; see the file COPYING. If not, see
<http://www.gnu.org/licenses/>.  */

OUTPUT_FORMAT("elf64-x86-64")
OUTPUT_ARCH(i386:x86-64)

PHDRS {
	ph_text   PT_LOAD FLAGS (0x7);
	ph_rodata PT_LOAD FLAGS (0x6);
	ph_data   PT_LOAD FLAGS (0x6);
	ph_dyn    PT_DYNAMIC;
	ph_sce_procparam 0x61000001 FLAGS(0x4);
}

SECTIONS {
	PROVIDE_HIDDEN (__image_start = .);

	.text : ALIGN(CONSTANT(MAXPAGESIZE)) {
	    PROVIDE_HIDDEN (__text_start = .);
	    *(.text .text.*)
	    PROVIDE_HIDDEN (__text_end = .);
	} : ph_text

	.plt : { *(.plt) }

	.eh_frame_hdr : ALIGN(CONSTANT(MAXPAGESIZE)) {
	    PROVIDE_HIDDEN(__eh_frame_hdr_start = .);
	    KEEP(*(.eh_frame_hdr))
	    PROVIDE_HIDDEN(__eh_frame_hdr_end = .);
	} : ph_rodata

	.eh_frame : {
	    PROVIDE_HIDDEN(__eh_frame_start = .);
	    KEEP(*(.eh_frame))
	    PROVIDE_HIDDEN(__eh_frame_end = .);
	}

	.gcc_except_table : { *(.gcc_except_table*) }
	.data.rel.ro : { *(.data.rel.ro .data.rel.ro.*); }
	.got : { *(.got) }
	.got.plt : { *(.got.plt) }

	.rodata : { *(.rodata .rodata.*) }

	.preinit_array : {
	    PROVIDE_HIDDEN(__preinit_array_start = .);
	    KEEP(*(.preinit_array))
	    PROVIDE_HIDDEN(__preinit_array_start = .);
	}
	.init_array : {
	    PROVIDE_HIDDEN(__init_array_start = .);
	    KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*) SORT_BY_INIT_PRIORITY(.ctors.*)))
	    KEEP(*(.init_array .ctors))
	    PROVIDE_HIDDEN(__init_array_end = .);
	}
	.fini_array : {
	    PROVIDE_HIDDEN(__fini_array_start = .);
	    KEEP(*(SORT_BY_INIT_PRIORITY(.fini_array.*) SORT_BY_INIT_PRIORITY(.dtors.*)))
	    KEEP(*(.fini_array .dtors))
	    PROVIDE_HIDDEN(__fini_array_end = .);
	}

	.dynamic : ALIGN(CONSTANT(MAXPAGESIZE)) {
	    PROVIDE_HIDDEN (_DYNAMIC = .);
	    *(.dynamic)
	} : ph_rodata : ph_dyn

	.data : ALIGN(CONSTANT(MAXPAGESIZE)) {
	    *(.data .data.*)
	} : ph_data

	.bss : {
	    PROVIDE_HIDDEN (__bss_start = .);
	    *(.bss .bss.*);
	    *(COMMON)
	    PROVIDE_HIDDEN (__bss_end = .);
	}

	/* 96 bytes of zeros, measured off the console - see the header
	 * comment. Written as twelve QUADs rather than a dot-advance so the
	 * section is PROGBITS with real contents: a section whose only
	 * content is `. = . + 96` can come out NOBITS, and then the segment
	 * is in the table with nothing behind it.
	 */
	.sce_process_param : ALIGN(32) {
	    KEEP(*(.sce_process_param))
	    QUAD(0); QUAD(0); QUAD(0); QUAD(0); QUAD(0); QUAD(0);
	    QUAD(0); QUAD(0); QUAD(0); QUAD(0); QUAD(0); QUAD(0);
	} : ph_sce_procparam

	PROVIDE_HIDDEN (__image_end = .);
}

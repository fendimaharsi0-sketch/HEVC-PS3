/*
 * Embeds the compiled Cell SPU HEVC ELF binary into PPU .rodata
 */
	.section .rodata
	.balign 16
	.globl spu_hevc_elf
	.type spu_hevc_elf, @object
spu_hevc_elf:
	.incbin "spu_hevc.elf"
.Lspu_hevc_elf_end:
	.size spu_hevc_elf, .Lspu_hevc_elf_end - spu_hevc_elf

	.balign 4
	.globl spu_hevc_elf_size
	.type spu_hevc_elf_size, @object
spu_hevc_elf_size:
	.int .Lspu_hevc_elf_end - spu_hevc_elf
	.size spu_hevc_elf_size, 4

	.balign 16
	.globl spu_hevc_ent_elf
	.type spu_hevc_ent_elf, @object
spu_hevc_ent_elf:
	.incbin "spu_hevc_ent.elf"
.Lspu_hevc_ent_elf_end:
	.size spu_hevc_ent_elf, .Lspu_hevc_ent_elf_end - spu_hevc_ent_elf

	.balign 4
	.globl spu_hevc_ent_elf_size
	.type spu_hevc_ent_elf_size, @object
spu_hevc_ent_elf_size:
	.int .Lspu_hevc_ent_elf_end - spu_hevc_ent_elf
	.size spu_hevc_ent_elf_size, 4

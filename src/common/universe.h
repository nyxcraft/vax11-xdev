/* GENERATED from universes.tsv by mkuniverse.py -- do not edit. */
#ifndef VAX11_UNIVERSE_H
#define VAX11_UNIVERSE_H

/* apsim personality flags (0 = plain BSD era, governed by Kern) */
enum univ_flag {
	UF_NONE,
	UF_SYS3,
	UF_SVR2,
	UF_K44,
	UF_ULTRIX,
	UF_NET2,
	UF_NETBSD,
	UF_V8,
	UF_V9,
	UF_V10,
	UF_OPENBSD,
	UF_OPENBSD64,
};

/* __univ era ids: the value ld stamps and libc dispatches on. */
#define UNIV_SYS3     3
#define UNIV_SVR2     5
#define UNIV_32V      7
#define UNIV_3BSD     30
#define UNIV_BSD40    41
#define UNIV_BSD41    41
#define UNIV_BSD41C   41
#define UNIV_V8       41
#define UNIV_V9       41
#define UNIV_V10      41
#define UNIV_BSD42    42
#define UNIV_BSD43    43
#define UNIV_BSD43TAHOE 43
#define UNIV_NET1     43
#define UNIV_BSD43RENO 43
#define UNIV_BSD44    44
#define UNIV_BSD44LITE1 44
#define UNIV_BSD44LITE2 44
#define UNIV_ULTRIX   42
#define UNIV_NET2     43
#define UNIV_NETBSDAOUT 210
#define UNIV_NETBSD15ELF 211
#define UNIV_NETBSD   212
#define UNIV_OPENBSD  201
#define UNIV_OPENBSDELF 201
#define UNIV_OPENBSD64 202

/* X(name, univ_id, apsim_kern, apsim_flag, ld_round, "desc") */
#define UNIVERSE_TABLE(X) \
	X("sys3", 3, 0, UF_SYS3, 0x1FF, "UNIX System III") \
	X("svr2", 5, 0, UF_SVR2, 0x1FF, "UNIX System V Release 2") \
	X("32v", 7, 7, UF_NONE, 0x1FF, "UNIX/32V (V7-lineage VAX ABI)") \
	X("3bsd", 30, 30, UF_NONE, 0x3FF, "3BSD") \
	X("bsd40", 41, 41, UF_NONE, 0, "4.0BSD") \
	X("bsd41", 41, 41, UF_NONE, 0, "4.1BSD") \
	X("bsd41c", 41, 41, UF_NONE, 0, "4.1cBSD") \
	X("v8", 41, 41, UF_V8, 0, "Research UNIX 8th Edition (VAX, Bell Labs; 4.1-lineage ABI)") \
	X("v9", 41, 41, UF_V9, 0, "Research UNIX 9th Edition (Sun-port source; VAX via V8/Kv8 ABI)") \
	X("v10", 41, 41, UF_V10, 0, "Research UNIX 10th Edition (VAX, Bell Labs; V8/Kv8 ABI)") \
	X("bsd42", 42, 42, UF_NONE, 0, "4.2BSD") \
	X("bsd43", 43, 43, UF_NONE, 0, "4.3BSD") \
	X("bsd43tahoe", 43, 43, UF_NONE, 0, "4.3BSD-Tahoe") \
	X("net1", 43, 43, UF_NONE, 0, "4.3BSD-Net/1 (networking release 1)") \
	X("bsd43reno", 43, 43, UF_NET2, 0, "4.3BSD-Reno") \
	X("bsd44", 44, 44, UF_K44, 0, "4.4BSD") \
	X("bsd44lite1", 44, 44, UF_K44, 0, "4.4BSD-Lite1 (de-encumbered; same k44 ABI)") \
	X("bsd44lite2", 44, 44, UF_K44, 0, "4.4BSD-Lite2 (adds SysV shm + undelete; apsim K44lite2)") \
	X("ultrix", 42, 42, UF_ULTRIX, 0, "Ultrix-32") \
	X("net2", 43, 43, UF_NET2, 0, "4.3BSD-Net/2") \
	X("netbsdaout", 210, 0, UF_NETBSD, 0, "NetBSD/vax 1.2-1.5 (a.out MID_VAX; COMPAT_12 stat 188). Distinct __univ id so the universal libc's stubs emit this era's shape") \
	X("netbsd15elf", 211, 0, UF_NETBSD, 0, "NetBSD/vax 1.6-5.x (ELF, 32-bit time_t; COMPAT_30 stat 278)") \
	X("netbsd", 212, 0, UF_NETBSD, 0, "NetBSD/vax 6-10 (ELF, 64-bit time_t; __stat50 439). ids ascend by era (210<211<212, all > openbsd 202) so each stat number is distinct in __univ order") \
	X("openbsd", 201, 0, UF_OPENBSD, 0, "OpenBSD/vax 2.7-5.3 (MID_VAX a.out, 32-bit time_t)") \
	X("openbsdelf", 201, 0, UF_OPENBSD, 0, "OpenBSD/vax 5.4 (ELF32 EM_VAX, 32-bit time_t; same ABI as 2.7-5.3)") \
	X("openbsd64", 202, 0, UF_OPENBSD64, 0, "OpenBSD/vax 5.5-5.8 (ELF32, 64-bit time_t/ino_t: wider stat/timeval)") \

/* X(alias, canonical) -- period/historical input spellings */
#define UNIVERSE_ALIASES(X) \
	X("sysiii", "sys3") \
	X("system3", "sys3") \
	X("iii", "sys3") \
	X("s3", "sys3") \
	X("sysv", "svr2") \
	X("s5", "svr2") \
	X("att", "svr2") \
	X("v7", "32v") \
	X("bsd3", "3bsd") \
	X("4.0", "bsd40") \
	X("4.0bsd", "bsd40") \
	X("4bsd", "bsd40") \
	X("4.1", "bsd41") \
	X("4.1bsd", "bsd41") \
	X("4.1c", "bsd41c") \
	X("4.1cbsd", "bsd41c") \
	X("8e", "v8") \
	X("eighth", "v8") \
	X("8thedition", "v8") \
	X("9e", "v9") \
	X("ninth", "v9") \
	X("9thedition", "v9") \
	X("10e", "v10") \
	X("tenth", "v10") \
	X("10thedition", "v10") \
	X("4.2", "bsd42") \
	X("4.2bsd", "bsd42") \
	X("4.3", "bsd43") \
	X("4.3bsd", "bsd43") \
	X("ucb", "bsd43") \
	X("4.3tahoe", "bsd43tahoe") \
	X("tahoe", "bsd43tahoe") \
	X("net/1", "net1") \
	X("reno", "bsd43reno") \
	X("4.4", "bsd44") \
	X("4.4bsd", "bsd44") \
	X("lite", "bsd44") \
	X("4.4lite1", "bsd44lite1") \
	X("lite1", "bsd44lite1") \
	X("4.4lite2", "bsd44lite2") \
	X("lite2", "bsd44lite2") \
	X("ult", "ultrix") \
	X("net/2", "net2") \
	X("nbsd-aout", "netbsdaout") \
	X("netbsd12", "netbsdaout") \
	X("netbsd13", "netbsdaout") \
	X("netbsd15", "netbsdaout") \
	X("netbsd16", "netbsd15elf") \
	X("netbsd5", "netbsd15elf") \
	X("nbsd-elf32", "netbsd15elf") \
	X("nbsd", "netbsd") \
	X("netbsd6", "netbsd") \
	X("netbsd9", "netbsd") \
	X("netbsd10", "netbsd") \
	X("obsd", "openbsd") \
	X("openbsd-aout", "openbsd") \
	X("obsd-elf", "openbsdelf") \
	X("openbsdvax", "openbsdelf") \
	X("obsd64", "openbsd64") \
	X("openbsd-elf64", "openbsd64") \

#define UNIVERSE_COUNT 26

#endif /* VAX11_UNIVERSE_H */

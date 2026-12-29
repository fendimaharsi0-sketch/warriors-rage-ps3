// license:BSD-3-Clause
// copyright-holders:Bryan McPhail
/****************************************************************************

    NEC V20/V30/V33 emulator - V33A core of the standalone V53A port

    Ported from MAME src/devices/cpu/nec/nec.cpp + necpriv.ipp (V33 paths
    only; V20/V30/V25 quirks and the 8080 emulation mode are not needed on
    the V33A: BRKEM is rejected there and the mode flag can never clear).

    (Re)Written June-September 2000 by Bryan McPhail (mish@tendril.co.uk) based
    on code by Oliver Bergmann (Raul_Bloodworth@hotmail.com) who based code
    on the i286 emulator by Fabrice Frances which had initial work based on
    David Hedley's pcemu(!).

    This new core features 99% accurate cycle counts for each processor,
    there are still some complex situations where cycle counts are wrong,
    typically where a few instructions have differing counts for odd/even
    source and odd/even destination memory operands.

    Flag settings are also correct for the NEC processors rather than the
    I86 versions.

    Changelist:

    22/02/2003:
        Removed cycle counts from memory accesses - they are certainly wrong,
        and there is already a memory access cycle penalty in the opcodes
        using them.

        Fixed save states.

        Fixed ADJBA/ADJBS/ADJ4A/ADJ4S flags/return values for all situations.
        (Fixes bugs in Geostorm and Thunderblaster)

        Fixed carry flag on NEG (I thought this had been fixed circa Mame 0.58,
        but it seems I never actually submitted the fix).

        Fixed many cycle counts in instructions and bug in cycle count
        macros (odd word cases were testing for odd instruction word address
        not data address).

****************************************************************************/

#include "v53a.h"

#include <algorithm>
#include <cstring>
#include <iterator>

namespace v53 {

typedef uint8_t BOOLEAN;
typedef uint8_t BYTE;
typedef uint16_t WORD;
typedef uint32_t DWORD;

#define BIT(x, n) (((x) >> (n)) & 1)
#define LOGMASKED(mask, ...) do { } while (0)
#define LOG_BUSLOCK (1 << 1)

/*********************** necpriv.ipp ***********************/

namespace {

/* Cpu types, steps of 8 to help the cycle count calculation */
#define V33_TYPE 0
#define V30_TYPE 8
#define V20_TYPE 16
#define V25_TYPE 24

/* interrupt vectors */
enum
{
	NEC_DIVIDE_VECTOR   = 0,
	NEC_TRAP_VECTOR     = 1,
	NEC_NMI_VECTOR      = 2,
	NEC_BRKV_VECTOR     = 4,
	NEC_CHKIND_VECTOR   = 5
};

/* interrupt sources */
enum INTSOURCES
{
	BRK     = 0,
	INT_IRQ = 1,
	NMI_IRQ = 2
};


enum SREGS { DS1=0, PS, SS, DS0 };
enum WREGS { AW=0, CW, DW, BW, SP, BP, IX, IY };
enum BREGS {
	// little-endian host (checked in v53a.h)
	AL = 0x0,
	AH = 0x1,
	CL = 0x2,
	CH = 0x3,
	DL = 0x4,
	DH = 0x5,
	BL = 0x6,
	BH = 0x7
};

#define CLEAR_LINE 0

#define Sreg(x) m_sregs[x]
#define Wreg(x) m_regs.w[x]
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define Breg(x) m_regs.b[(x) ^ 1]
#else
#define Breg(x) m_regs.b[x]
#endif

#define PC()    ((Sreg(PS)<<4)+m_ip)

#define CF      (m_CarryVal!=0)
#define SF      (m_SignVal<0)
#define ZF      (m_ZeroVal==0)
#define PF      parity_table[(BYTE)m_ParityVal]
#define AF      (m_AuxVal!=0)
#define OF      (m_OverVal!=0)

/************************************************************************/

// m_chip_type is always V33_TYPE: addresses always go through v33_translate()
#define read_mem_byte(a)        mem_rb(v33_translate(a))
#define read_mem_word(a)        mem_rw(v33_translate(a))
#define write_mem_byte(a,d)     mem_wb(v33_translate(a), (d))
#define write_mem_word(a,d)     mem_ww(v33_translate(a), (d))

#define read_port_byte(a)       io_read_byte(a)
#define read_port_word(a)       io_read_word(a)
#define write_port_byte(a,d)    io_write_byte((a),(d))
#define write_port_word(a,d)    io_write_word((a),(d))

/************************************************************************/

#define CHANGE_PC do { EMPTY_PREfetch(); } while (0)

#define SegBase(Seg) (Sreg(Seg) << 4)

#define DefaultBase(Seg) ((m_seg_prefix && (Seg==DS0 || Seg==SS)) ? m_prefix_base : Sreg(Seg) << 4)

#define GetMemB(Seg,Off) (read_mem_byte(DefaultBase(Seg) + (Off)))
#define GetMemW(Seg,Off) (read_mem_word(DefaultBase(Seg) + (Off)))

#define PutMemB(Seg,Off,x) { write_mem_byte(DefaultBase(Seg) + (Off), (x)); }
#define PutMemW(Seg,Off,x) { write_mem_word(DefaultBase(Seg) + (Off), (x)); }

/* prefetch timing */

#define EMPTY_PREfetch()    m_prefetch_reset = 1


#define PUSH(val) { Wreg(SP) -= 2; write_mem_word(((Sreg(SS)<<4)+Wreg(SP)), val); }
#define POP(var) { Wreg(SP) += 2; var = read_mem_word(((Sreg(SS)<<4) + ((Wreg(SP)-2) & 0xffff))); }

#define PUSH80(val) { Wreg(BP) -= 2; write_mem_word(((Sreg(DS0)<<4)+Wreg(BP)), val); }
#define POP80(var) { Wreg(BP) += 2; var = read_mem_word(((Sreg(DS0)<<4) + ((Wreg(BP)-2) & 0xffff))); }

#define BRKXA(xa) { if (m_chip_type == V33_TYPE) { nec_brk(fetch()); m_xa = xa; } else logerror("%06x: %sXA instruction is V33 exclusive\n", PC(), xa ? "BRK" : "RET"); }
#define BRKEM { if (m_chip_type == V33_TYPE) logerror("%06x: BRKEM not supported on V33\n",PC()); else nec_brk(fetch()); }

#define GetModRM uint32_t ModRM=fetch()

/* Cycle count macros:
    CLK  - cycle count is the same on all processors
    CLKS - cycle count differs between processors, list all counts
    CLKW - cycle count for word read/write differs for odd/even source/destination address
    CLKM - cycle count for reg/mem instructions
    CLKR - cycle count for reg/mem instructions with different counts for odd/even addresses

    Prefetch & buswait time is not emulated.
    Extra cycles for PUSH'ing or POP'ing registers to odd addresses is not emulated.
*/

#define CLK(all) do { int cc = all; m_cur_cycles+=cc; m_icount-=cc; } while(0)
#define CLKS(v20,v30,v33,v25) do { const uint32_t ccount=(v20<<16)|(v30<<8)|v33; CLK((ccount>>m_chip_type)&0x7f); } while(0)
#define CLKW(v20o,v30o,v33o,v25o,v20e,v30e,v33e,v25e,addr) do { const uint32_t ocount=(v20o<<16)|(v30o<<8)|v33o, ecount=(v20e<<16)|(v30e<<8)|v33e; CLK((addr&1)?((ocount>>m_chip_type)&0x7f):((ecount>>m_chip_type)&0x7f)); } while(0)
#define CLKM(v20,v30,v33,v25,v20m,v30m,v33m,v25m) do { const uint32_t ccount=(v20<<16)|(v30<<8)|v33, mcount=(v20m<<16)|(v30m<<8)|v33m; CLK(( ModRM >=0xc0 )?((ccount>>m_chip_type)&0x7f):((mcount>>m_chip_type)&0x7f)); } while(0)
#define CLKR(v20o,v30o,v33o,v25o,v20e,v30e,v33e,v25e,vall,v25all,addr) do { const uint32_t ocount=(v20o<<16)|(v30o<<8)|v33o, ecount=(v20e<<16)|(v30e<<8)|v33e; if (ModRM >=0xc0) CLK(vall); else CLK((addr&1)?((ocount>>m_chip_type)&0x7f):((ecount>>m_chip_type)&0x7f)); } while(0)

/************************************************************************/
#define CompressFlags() (WORD)(int(CF) | 0x02 | (int(PF) << 2) | (int(AF) << 4) | (int(ZF) << 6) \
				| (int(SF) << 7) | (m_TF << 8) | (m_IF << 9) \
				| (m_DF << 10) | (int(OF) << 11) | 0x7000 | (m_MF << 15))

#define ExpandFlags(f) \
{ \
	m_CarryVal = (f) & 0x0001; \
	m_ParityVal = !((f) & 0x0004); \
	m_AuxVal = (f) & 0x0010; \
	m_ZeroVal = !((f) & 0x0040); \
	m_SignVal = (f) & 0x0080 ? -1 : 0; \
	m_TF = ((f) & 0x0100) == 0x0100; \
	m_IF = ((f) & 0x0200) == 0x0200; \
	m_DF = ((f) & 0x0400) == 0x0400; \
	m_OverVal = (f) & 0x0800; \
	m_MF = (((f) & 0x8000) == 0x8000) || m_em; \
}

} // anonymous namespace

/*********************** nec.cpp ***********************/

void V53A::prefetch()
{
	m_prefetch_count--;
}

void V53A::do_prefetch()
{
#ifdef __PS3__
	// Exact O(1) prefetch bookkeeping (m_prefetch_cycles == 1, m_prefetch_size == 6)
	if (__builtin_expect(m_prefetch_count < 0, 0))
	{
		const int32_t need = -m_prefetch_count;
		m_prefetch_count = 0;
		if (m_cur_cycles > need) m_cur_cycles -= need;
		else { m_icount -= need; m_cur_cycles = 0; }
	}
	if (m_prefetch_reset)
	{
		m_prefetch_count = 0;
		m_prefetch_reset = 0;
		return;
	}
	const int32_t room = m_prefetch_size - m_prefetch_count;
	if (room > 0 && m_cur_cycles > 0)
	{
		const int32_t fill = (m_cur_cycles < room) ? m_cur_cycles : room;
		m_cur_cycles -= fill;
		m_prefetch_count += fill;
	}
	return;
#endif
	/* The implementation is not accurate, but comes close.
	 * It does not respect that the V30 will fetch two bytes
	 * at once directly, but instead uses only 2 cycles instead
	 * of 4. There are however only very few sources publicly
	 * available and they are vague.
	 */
	while (m_prefetch_count < 0)
	{
		m_prefetch_count++;
		if (m_cur_cycles > m_prefetch_cycles)
			m_cur_cycles -= m_prefetch_cycles;
		else
			m_icount -= m_prefetch_cycles;
	}

	if (m_prefetch_reset)
	{
		m_prefetch_count = 0;
		m_prefetch_reset = 0;
		return;
	}

	while (m_cur_cycles >= m_prefetch_cycles && m_prefetch_count < m_prefetch_size)
	{
		m_cur_cycles -= m_prefetch_cycles;
		m_prefetch_count++;
	}
}

uint8_t V53A::fetch()
{
	prefetch();
	const uint32_t a = (Sreg(PS)<<4) + m_ip++;
#ifdef __PS3__
	if (__builtin_expect(!m_xa && m_fast_base != nullptr, 1))
	{
		const uint32_t hi = a & 0xF0000u;
		if (__builtin_expect(hi != m_code_hi, 0))
		{
			m_code_hi = hi;
			m_code_ptr = m_fast_base + ((uint32_t(m_fast_bank[hi >> 16]) << 16) & m_fast_mask);
		}
		return m_code_ptr[(a & 0xFFFFu) ^ V53_BYTE_XOR];
	}
#endif
	return mem_rb(v33_translate(a));
}

uint16_t V53A::fetchword()
{
	uint16_t r = fetch();
	r |= (fetch()<<8);
	return r;
}

#ifdef __PS3__
#define V53_GET_EA(m) fast_get_ea(m)
#define V53_DISPATCH(op) fast_dispatch(op)
inline uint32_t V53A::fast_get_ea(uint32_t modrm)
{
	const uint32_t rm = modrm & 7;
	switch (modrm & 0xC0)
	{
	case 0x00:
		switch (rm)
		{
		case 0: m_EO = Wreg(BW) + Wreg(IX); m_EA = DefaultBase(DS0) + m_EO; return m_EA;
		case 1: m_EO = Wreg(BW) + Wreg(IY); m_EA = DefaultBase(DS0) + m_EO; return m_EA;
		case 2: m_EO = Wreg(BP) + Wreg(IX); m_EA = DefaultBase(SS)  + m_EO; return m_EA;
		case 3: m_EO = Wreg(BP) + Wreg(IY); m_EA = DefaultBase(SS)  + m_EO; return m_EA;
		case 4: m_EO = Wreg(IX);            m_EA = DefaultBase(DS0) + m_EO; return m_EA;
		case 5: m_EO = Wreg(IY);            m_EA = DefaultBase(DS0) + m_EO; return m_EA;
		case 6: m_EO = fetch(); m_EO += fetch() << 8; m_EA = DefaultBase(DS0) + m_EO; return m_EA;
		case 7: m_EO = Wreg(BW);            m_EA = DefaultBase(DS0) + m_EO; return m_EA;
		}
		break;
	case 0x40:
	{
		const int8_t d8 = (int8_t)fetch();
		switch (rm)
		{
		case 0: m_EO = Wreg(BW) + Wreg(IX) + d8; m_EA = DefaultBase(DS0) + m_EO; return m_EA;
		case 1: m_EO = Wreg(BW) + Wreg(IY) + d8; m_EA = DefaultBase(DS0) + m_EO; return m_EA;
		case 2: m_EO = Wreg(BP) + Wreg(IX) + d8; m_EA = DefaultBase(SS)  + m_EO; return m_EA;
		case 3: m_EO = Wreg(BP) + Wreg(IY) + d8; m_EA = DefaultBase(SS)  + m_EO; return m_EA;
		case 4: m_EO = Wreg(IX) + d8;            m_EA = DefaultBase(DS0) + m_EO; return m_EA;
		case 5: m_EO = Wreg(IY) + d8;            m_EA = DefaultBase(DS0) + m_EO; return m_EA;
		case 6: m_EO = Wreg(BP) + d8;            m_EA = DefaultBase(SS)  + m_EO; return m_EA;
		case 7: m_EO = Wreg(BW) + d8;            m_EA = DefaultBase(DS0) + m_EO; return m_EA;
		}
		break;
	}
	case 0x80:
	{
		uint16_t e16 = fetch();
		e16 += fetch() << 8;
		m_E16 = e16;
		const int16_t d16 = (int16_t)e16;
		switch (rm)
		{
		case 0: m_EO = Wreg(BW) + Wreg(IX) + d16; m_EA = DefaultBase(DS0) + m_EO; return m_EA;
		case 1: m_EO = Wreg(BW) + Wreg(IY) + d16; m_EA = DefaultBase(DS0) + m_EO; return m_EA;
		case 2: m_EO = Wreg(BP) + Wreg(IX) + d16; m_EA = DefaultBase(SS)  + m_EO; return m_EA;
		case 3: m_EO = Wreg(BP) + Wreg(IY) + d16; m_EA = DefaultBase(SS)  + m_EO; return m_EA;
		case 4: m_EO = Wreg(IX) + d16;            m_EA = DefaultBase(DS0) + m_EO; return m_EA;
		case 5: m_EO = Wreg(IY) + d16;            m_EA = DefaultBase(DS0) + m_EO; return m_EA;
		case 6: m_EO = Wreg(BP) + d16;            m_EA = DefaultBase(SS)  + m_EO; return m_EA;
		case 7: m_EO = Wreg(BW) + d16;            m_EA = DefaultBase(DS0) + m_EO; return m_EA;
		}
		break;
	}
	}
	return m_EA;
}
#else
#define V53_GET_EA(m) (this->*s_GetEA[m])()
#define V53_DISPATCH(op) (this->*s_nec_instruction[op])()
#endif

#include "v53a_necinstr.h"
#include "v53a_necmacro.h"
#include "v53a_necea.h"
#include "v53a_necmodrm.h"

#if defined(__PS3__) && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
// Eliminate global Mod_RM TOC memory loads across ALL 256 V33A handlers!
// Pure bit math exact match to breg_name[8]={0,2,4,6,1,3,5,7}, wreg_name[8]={0..7}.
#undef RegWord
#undef RegByte
#undef GetRMWord
#undef PutbackRMWord
#undef PutRMWord
#undef GetRMByte
#undef PutRMByte
#undef PutbackRMByte
#undef PutImmRMWord
#undef PutImmRMByte
#define V53_REG_W_IDX(m) (((m) >> 3) & 7u)
#define V53_RM_W_IDX(m)  ((m) & 7u)
#define V53_REG_B_IDX(m) ((((m) >> 3) & 3u) << 1 | (((m) >> 5) & 1u))
#define V53_RM_B_IDX(m)  ((((m) & 3u) << 1) | (((m) >> 2) & 1u))
#define RegWord(ModRM) Wreg(V53_REG_W_IDX(ModRM))
#define RegByte(ModRM) Breg(V53_REG_B_IDX(ModRM))
#define GetRMWord(ModRM) ((ModRM) >= 0xc0 ? Wreg(V53_RM_W_IDX(ModRM)) : (V53_GET_EA(ModRM), read_mem_word(m_EA)))
#define PutbackRMWord(ModRM,val) do { if ((ModRM) >= 0xc0) Wreg(V53_RM_W_IDX(ModRM)) = (val); else write_mem_word(m_EA, (val)); } while(0)
#define PutRMWord(ModRM,val) do { if ((ModRM) >= 0xc0) Wreg(V53_RM_W_IDX(ModRM)) = (val); else { V53_GET_EA(ModRM); write_mem_word(m_EA, (val)); } } while(0)
#define PutImmRMWord(ModRM) do { if ((ModRM) >= 0xc0) Wreg(V53_RM_W_IDX(ModRM)) = fetchword(); else { V53_GET_EA(ModRM); WORD _v = fetchword(); write_mem_word(m_EA, _v); } } while(0)
#define GetRMByte(ModRM) ((ModRM) >= 0xc0 ? Breg(V53_RM_B_IDX(ModRM)) : read_mem_byte(V53_GET_EA(ModRM)))
#define PutRMByte(ModRM,val) do { if ((ModRM) >= 0xc0) Breg(V53_RM_B_IDX(ModRM)) = (val); else write_mem_byte(V53_GET_EA(ModRM), (val)); } while(0)
#define PutImmRMByte(ModRM) do { if ((ModRM) >= 0xc0) Breg(V53_RM_B_IDX(ModRM)) = fetch(); else { V53_GET_EA(ModRM); write_mem_byte(m_EA, fetch()); } } while(0)
#define PutbackRMByte(ModRM,val) do { if ((ModRM) >= 0xc0) Breg(V53_RM_B_IDX(ModRM)) = (val); else write_mem_byte(m_EA, (val)); } while(0)
#endif

static uint8_t parity_table[256];

uint8_t V53A::fetchop()
{
	prefetch();
	const uint32_t a = (Sreg(PS)<<4) + m_ip++;
#ifdef __PS3__
	if (__builtin_expect(!m_xa && m_fast_base != nullptr, 1))
	{
		const uint32_t hi = a & 0xF0000u;
		if (__builtin_expect(hi != m_code_hi, 0))
		{
			m_code_hi = hi;
			m_code_ptr = m_fast_base + ((uint32_t(m_fast_bank[hi >> 16]) << 16) & m_fast_mask);
		}
		return m_code_ptr[(a & 0xFFFFu) ^ V53_BYTE_XOR];
	}
#endif
	return mem_rb(v33_translate(a));
}

uint16_t V53A::mem_rw(uint32_t a)
{
	a &= 0xffffff;
#ifdef __SPU__
	if (!(a & 1)) return spu_v53_mem_rw(a);
	return uint16_t(spu_v53_mem_rb(a) | (spu_v53_mem_rb(a + 1) << 8));
#else
	if (!(a & 1) && m_fast_base)
	{
		const uint32_t o = fast_offset(a);
#if defined(__PS3__) && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
		uint16_t be;
		std::memcpy(&be, m_fast_base + o, 2);
		return __builtin_bswap16(be);
#else
		// (as the 16-bit callback: both bytes from the bank of the first)
		return uint16_t(m_fast_base[o ^ V53_BYTE_XOR] | (m_fast_base[((o + 1) & m_fast_mask) ^ V53_BYTE_XOR] << 8));
#endif
	}
	if (!(a & 1) && cb.mem_read16)
		return cb.mem_read16(a);
	return uint16_t(mem_rb(a) | (mem_rb(a + 1) << 8));
#endif
}

void V53A::mem_ww(uint32_t a, uint16_t d)
{
	a &= 0xffffff;
#ifdef __SPU__
	if (!(a & 1)) { spu_v53_mem_ww(a, d); return; }
	spu_v53_mem_wb(a, uint8_t(d));
	spu_v53_mem_wb(a + 1, uint8_t(d >> 8));
#else
	if (!(a & 1) && m_fast_base)
	{
		const uint32_t o = fast_offset(a);
#if defined(__PS3__) && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
		const uint16_t le = __builtin_bswap16(d);
		std::memcpy(m_fast_base + o, &le, 2);
		return;
#else
		m_fast_base[o ^ V53_BYTE_XOR] = uint8_t(d);
		m_fast_base[((o + 1) & m_fast_mask) ^ V53_BYTE_XOR] = uint8_t(d >> 8);
		return;
#endif
	}
	if (!(a & 1) && cb.mem_write16)
	{
		cb.mem_write16(a, d);
		return;
	}
	mem_wb(a, uint8_t(d));
	mem_wb(a + 1, uint8_t(d >> 8));
#endif
}

uint16_t V53A::flags() const
{
	return CompressFlags();
}

/***************************************************************************/

void V53A::core_reset()
{
	// the V30 leaves its general registers undefined on reset; unverified on the other variants
	if (!has_v30_quirks())
		std::fill(std::begin(m_regs.w), std::end(m_regs.w), 0);

	m_ip = 0;
	m_prev_ip = 0;
	m_rep_ip = 0;
	m_TF = 0;
	m_IF = 0;
	m_DF = 0;
	m_MF = 1;
	m_em = 1;
	m_SignVal = 0;
	m_AuxVal = 0;
	m_OverVal = 0;
	m_ZeroVal = 1;
	m_CarryVal = 0;
	m_ParityVal = 1;
	m_pending_irq = 0;
	m_nmi_state = 0;
	m_irq_state = 0;
	m_poll_state = 1;
	m_halted = 0;
	m_rep_params = 0;
	m_io_retry = false;
	m_io_word_pending = false;
	m_io_word_latch = 0;

	if (m_chip_type == V33_TYPE)
		m_xa = false;

	Sreg(PS) = 0xffff;
	Sreg(SS) = 0;
	Sreg(DS0) = 0;
	Sreg(DS1) = 0;

	CHANGE_PC;
}


void V53A::nec_interrupt(unsigned int_num, int/*INTSOURCES*/ source)
{
	uint32_t dest_seg, dest_off;

	m_rep_params = 0;
	i_pushf();
	m_TF = m_IF = 0;
	m_MF = 1;

	if (source == INT_IRQ)  /* get vector */
		int_num = standard_irq_callback();

	dest_off = read_mem_word(int_num*4);
	dest_seg = read_mem_word(int_num*4+2);

	PUSH(Sreg(PS));
	PUSH(m_ip);
	m_prev_ip = m_ip = (WORD)dest_off;
	Sreg(PS) = (WORD)dest_seg;
	CHANGE_PC;
}

void V53A::nec_trap()
{
	V53_DISPATCH(fetchop());
	nec_interrupt(NEC_TRAP_VECTOR, BRK);
}

void V53A::nec_brk(unsigned int_num)
{
	if (m_chip_type != V33_TYPE)
	{
		m_em = 0;
		m_MF = 0;
		i_pushf();
		PUSH(Sreg(PS));
		PUSH(m_ip);
	}
	m_prev_ip = m_ip = read_mem_word(int_num*4);
	Sreg(PS) = read_mem_word(int_num*4+2);
	CHANGE_PC;
}

void V53A::external_int()
{
	if (m_pending_irq & NMI_IRQ)
	{
		nec_interrupt(NEC_NMI_VECTOR, NMI_IRQ);
		m_pending_irq &= ~NMI_IRQ;
	}
	else if (m_pending_irq)
	{
		/* the actual vector is retrieved after pushing flags */
		/* and clearing the IF */
		nec_interrupt((uint32_t)-1, INT_IRQ);
		m_irq_state = CLEAR_LINE;
		m_pending_irq &= ~INT_IRQ;
	}
}

/****************************************************************************/
/*                             OPCODES                                      */
/****************************************************************************/

#include "v53a_necinstr.hxx"

#ifdef __PS3__
void V53A::fast_dispatch(uint8_t op)
{
#include "v53a_dispatch.h"
}
#endif

/*****************************************************************************/

void V53A::set_int_line(int state)
{
	m_irq_state = state;
	if (state == CLEAR_LINE)
		m_pending_irq &= ~INT_IRQ;
	else
	{
		m_pending_irq |= INT_IRQ;
		m_halted = 0;
	}
}

void V53A::set_nmi_line(int state)
{
	if (m_nmi_state == uint32_t(state))
		return;
	m_nmi_state = state;
	if (state != CLEAR_LINE)
	{
		m_pending_irq |= NMI_IRQ;
		m_halted = 0;
	}
}

void V53A::set_poll_line(int state)
{
	m_poll_state = state;
}

void V53A::core_start()
{
	unsigned int i, j, c;

	static const WREGS wreg_name[8]={ AW, CW, DW, BW, SP, BP, IX, IY };
	static const BREGS breg_name[8]={ AL, CL, DL, BL, AH, CH, DH, BH };

	for (i = 0; i < 256; i++)
	{
		for (j = i, c = 0; j > 0; j >>= 1)
			if (j & 1) c++;
		parity_table[i] = !(c & 1);
	}

	for (i = 0; i < 256; i++)
	{
		Mod_RM.reg.b[i] = breg_name[(i & 0x38) >> 3];
		Mod_RM.reg.w[i] = wreg_name[(i & 0x38) >> 3];
	}

	for (i = 0xc0; i < 0x100; i++)
	{
		Mod_RM.RM.w[i] = wreg_name[i & 7];
		Mod_RM.RM.b[i] = breg_name[i & 7];
	}

	m_no_interrupt = 0;
	m_cur_cycles = 0;
	m_prefetch_count = 0;
	m_prefetch_reset = 0;
	m_prefix_base = 0;
	m_seg_prefix = 0;
	m_EA = 0;
	m_EO = 0;
	m_E16 = 0;
	m_ip = 0;
	m_prev_ip = 0;
	m_rep_ip = 0;
	m_io_retry = false;
	m_io_word_pending = false;
	m_io_word_latch = 0;
	m_xa = false;
	m_icount = 0;

	memset(m_regs.w, 0x00, sizeof(m_regs.w));
	memset(m_sregs, 0x00, sizeof(m_sregs));
}

uint16_t V53A::nec_io_read_word(uint32_t a)
{
	a &= 0xffff;
	if (!(a & 1))
		return ext_io_read_word(a);

	// an odd word takes two cycles
	const uint8_t lo = io_read_byte(a);
	return uint16_t(lo | (io_read_byte((a + 1) & 0xffff) << 8));
}

void V53A::nec_io_write_word(uint32_t a, uint16_t v)
{
	a &= 0xffff;
	if (!(a & 1))
	{
		ext_io_write_word(a, v);
		return;
	}

	io_write_byte(a, uint8_t(v));
	io_write_byte((a + 1) & 0xffff, uint8_t(v >> 8));
}

void V53A::execute_run()
{
	if (m_halted)
	{
		stat_halted++;
		m_icount = 0;
		return;
	}

#ifdef __PS3__
	if (__builtin_expect(!m_xa && m_fast_base != nullptr, 1))
	{
		// Hoist hot V33A state into Cell PPU GPRs with __restrict__ fast-memory pointers
		// to eliminate per-instruction bl/blr calls (mem_rw/ww/rb/wb/fast_get_ea/do_prefetch)
		// and ~40-cycle Cell PPU Load-Hit-Store (LHS) stalls caused by this-> aliasing.
		uint8_t* const __restrict__ fbase = m_fast_base;
		const uint8_t* const __restrict__ fbank = m_fast_bank;
		const uint32_t fmask = m_fast_mask;
		uint16_t ip = m_ip;
		uint32_t ps_base = uint32_t(Sreg(PS)) << 4;
		uint32_t code_hi = m_code_hi;
		const uint8_t* __restrict__ code_ptr = m_code_ptr;
		int32_t icount = m_icount;
		int32_t pf_cnt = m_prefetch_count;
		uint8_t pf_rst = m_prefetch_reset;
		int32_t cur_cyc = 0;

		auto sync_out = [&]() __attribute__((always_inline)) {
			m_ip = ip;
			m_icount = icount;
			m_prefetch_count = pf_cnt;
			m_prefetch_reset = pf_rst;
			m_code_hi = code_hi;
			m_code_ptr = code_ptr;
			m_cur_cycles = cur_cyc;
		};
		auto sync_in = [&]() __attribute__((always_inline)) {
			ip = m_ip;
			ps_base = uint32_t(Sreg(PS)) << 4;
			icount = m_icount;
			pf_cnt = m_prefetch_count;
			pf_rst = m_prefetch_reset;
			code_hi = m_code_hi;
			code_ptr = m_code_ptr;
			cur_cyc = m_cur_cycles;
		};
		auto fast_f = [&]() __attribute__((always_inline)) -> uint8_t {
			pf_cnt--;
			const uint32_t a = ps_base + ip++;
			const uint32_t hi = a & 0xF0000u;
			if (__builtin_expect(hi != code_hi, 0))
			{
				code_hi = hi;
				code_ptr = fbase + ((uint32_t(fbank[hi >> 16]) << 16) & fmask);
			}
			return code_ptr[a & 0xFFFFu];
		};
		auto l_rb = [&](uint32_t a) __attribute__((always_inline)) -> uint8_t {
			a &= 0xFFFFFu;
			return fbase[((uint32_t(fbank[a >> 16]) << 16) | (a & 0xFFFFu)) & fmask];
		};
		auto l_wb = [&](uint32_t a, uint8_t d) __attribute__((always_inline)) {
			a &= 0xFFFFFu;
			fbase[((uint32_t(fbank[a >> 16]) << 16) | (a & 0xFFFFu)) & fmask] = d;
		};
		auto l_rw = [&](uint32_t a) __attribute__((always_inline)) -> uint16_t {
			a &= 0xFFFFFu;
			if (__builtin_expect(!(a & 1u), 1))
			{
				uint16_t be;
				std::memcpy(&be, fbase + (((uint32_t(fbank[a >> 16]) << 16) | (a & 0xFFFFu)) & fmask), 2);
				return __builtin_bswap16(be);
			}
			return uint16_t(l_rb(a) | (l_rb(a + 1u) << 8));
		};
		auto l_ww = [&](uint32_t a, uint16_t d) __attribute__((always_inline)) {
			a &= 0xFFFFFu;
			if (__builtin_expect(!(a & 1u), 1))
			{
				const uint16_t le = __builtin_bswap16(d);
				std::memcpy(fbase + (((uint32_t(fbank[a >> 16]) << 16) | (a & 0xFFFFu)) & fmask), &le, 2);
				return;
			}
			l_wb(a, uint8_t(d));
			l_wb(a + 1u, uint8_t(d >> 8));
		};
		auto l_push = [&](uint16_t v) __attribute__((always_inline)) {
			const uint16_t sp = (uint16_t)(Wreg(SP) - 2u);
			Wreg(SP) = sp;
			l_ww((uint32_t(Sreg(SS)) << 4) + sp, v);
		};
		auto l_pop = [&]() __attribute__((always_inline)) -> uint16_t {
			const uint16_t sp = Wreg(SP);
			Wreg(SP) = (uint16_t)(sp + 2u);
			return l_rw((uint32_t(Sreg(SS)) << 4) + sp);
		};
		bool seg_ov = false;
		uint32_t seg_ov_base = 0;
		auto l_ea = [&](uint32_t modrm) __attribute__((always_inline)) -> uint32_t {
			const uint32_t rm = modrm & 7u;
			uint32_t eo;
			switch (rm)
			{
			case 0: eo = Wreg(BW) + Wreg(IX); break;
			case 1: eo = Wreg(BW) + Wreg(IY); break;
			case 2: eo = Wreg(BP) + Wreg(IX); break;
			case 3: eo = Wreg(BP) + Wreg(IY); break;
			case 4: eo = Wreg(IX); break;
			case 5: eo = Wreg(IY); break;
			case 6:
				if (modrm < 0x40u) { const uint8_t lo = fast_f(); const uint8_t hi = fast_f(); eo = uint32_t(lo | (hi << 8)); }
				else eo = Wreg(BP);
				break;
			default: eo = Wreg(BW); break;
			}
			if (modrm >= 0x40u)
			{
				if (modrm < 0x80u) eo += (int8_t)fast_f();
				else { const uint8_t lo = fast_f(); const uint8_t hi = fast_f(); eo += (int16_t)(lo | (hi << 8)); }
			}
			const uint32_t seg = (rm == 2u || rm == 3u || (rm == 6u && modrm >= 0x40u)) ? Sreg(SS) : Sreg(DS0);
			const uint32_t base = __builtin_expect(seg_ov, 0) ? seg_ov_base : (seg << 4);
			return base + (eo & 0xFFFFu);
		};
		#define L_CLK(n) do { const int32_t _cc = (n); cur_cyc += _cc; icount -= _cc; } while (0)

		static constexpr uint8_t kBregMap[8] = { AL, CL, DL, BL, AH, CH, DH, BH };
		while (icount > 0)
		{
			if (__builtin_expect(icount <= m_soft_icount, 0))
			{
				sync_out();
				soft_cut_update();
				sync_in();
			}
			if (__builtin_expect(m_brc_hz != 0, 0))
				m_instr_elapsed = m_slice_len - icount;
			m_prev_ip = ip;

			if (__builtin_expect(!m_io_retry && m_pending_irq && m_no_interrupt == 0, 0))
			{
				if ((m_pending_irq & NMI_IRQ) || m_IF)
				{
					sync_out();
					external_int();
					sync_in();
				}
			}
			if (__builtin_expect(!m_io_retry && m_no_interrupt, 0))
				m_no_interrupt--;

			cur_cyc = 0;

			if (__builtin_expect(m_rep_params != 0, 0))
			{
				sync_out();
				cont_rep();
				sync_in();
			}
			else
			{
				seg_ov = false;
				uint8_t op = fast_f();
			l_dispatch:
				switch (op)
				{
				case 0x8B:
				{
					const uint32_t ModRM = fast_f();
					if (ModRM >= 0xC0u) { Wreg(V53_REG_W_IDX(ModRM)) = Wreg(V53_RM_W_IDX(ModRM)); L_CLK(2); }
					else { const uint32_t ea = l_ea(ModRM); Wreg(V53_REG_W_IDX(ModRM)) = l_rw(ea); L_CLK((ea & 1u) ? 7 : 5); }
					break;
				}
				case 0x8A:
				{
					const uint32_t ModRM = fast_f();
					if (ModRM >= 0xC0u) { Breg(V53_REG_B_IDX(ModRM)) = Breg(V53_RM_B_IDX(ModRM)); L_CLK(2); }
					else { Breg(V53_REG_B_IDX(ModRM)) = l_rb(l_ea(ModRM)); L_CLK(5); }
					break;
				}
				case 0x0B:
				{
					const uint32_t ModRM = fast_f();
					uint32_t dst = Wreg(V53_REG_W_IDX(ModRM));
					uint32_t src;
					if (ModRM >= 0xC0u) { src = Wreg(V53_RM_W_IDX(ModRM)); L_CLK(2); }
					else { const uint32_t ea = l_ea(ModRM); src = l_rw(ea); L_CLK((ea & 1u) ? 8 : 6); }
					ORW; Wreg(V53_REG_W_IDX(ModRM)) = (WORD)dst;
					break;
				}
				case 0x03:
				{
					const uint32_t ModRM = fast_f();
					uint32_t dst = Wreg(V53_REG_W_IDX(ModRM));
					uint32_t src;
					if (ModRM >= 0xC0u) { src = Wreg(V53_RM_W_IDX(ModRM)); L_CLK(2); }
					else { const uint32_t ea = l_ea(ModRM); src = l_rw(ea); L_CLK((ea & 1u) ? 8 : 6); }
					ADDW; Wreg(V53_REG_W_IDX(ModRM)) = (WORD)dst;
					break;
				}
				case 0x88:
				{
					const uint32_t ModRM = fast_f();
					const uint8_t src = Breg(V53_REG_B_IDX(ModRM));
					if (ModRM >= 0xC0u) { Breg(V53_RM_B_IDX(ModRM)) = src; L_CLK(2); }
					else { l_wb(l_ea(ModRM), src); L_CLK(3); }
					break;
				}
				case 0x89:
				{
					const uint32_t ModRM = fast_f();
					const uint16_t src = Wreg(V53_REG_W_IDX(ModRM));
					if (ModRM >= 0xC0u) { Wreg(V53_RM_W_IDX(ModRM)) = src; L_CLK(2); }
					else { const uint32_t ea = l_ea(ModRM); l_ww(ea, src); L_CLK((ea & 1u) ? 5 : 3); }
					break;
				}
				case 0x26:
					seg_ov = true;
					seg_ov_base = uint32_t(Sreg(DS1)) << 4;
					L_CLK(2);
					op = fast_f();
					goto l_dispatch;
				case 0x80:
				{
					const uint32_t ModRM = fast_f();
					uint32_t ea = 0;
					uint32_t dst = (ModRM >= 0xC0u) ? Breg(V53_RM_B_IDX(ModRM)) : (ea = l_ea(ModRM), l_rb(ea));
					const uint32_t src = fast_f();
					if (ModRM >= 0xC0u) L_CLK(2); else if ((ModRM & 0x38u) == 0x38u) L_CLK(6); else L_CLK(7);
					switch (ModRM & 0x38u)
					{
					case 0x00: ADDB;  if (ModRM >= 0xC0u) Breg(V53_RM_B_IDX(ModRM)) = (BYTE)dst; else l_wb(ea, (BYTE)dst); break;
					case 0x08: ORB;   if (ModRM >= 0xC0u) Breg(V53_RM_B_IDX(ModRM)) = (BYTE)dst; else l_wb(ea, (BYTE)dst); break;
					case 0x10: ADDCB; if (ModRM >= 0xC0u) Breg(V53_RM_B_IDX(ModRM)) = (BYTE)dst; else l_wb(ea, (BYTE)dst); break;
					case 0x18: SUBCB; if (ModRM >= 0xC0u) Breg(V53_RM_B_IDX(ModRM)) = (BYTE)dst; else l_wb(ea, (BYTE)dst); break;
					case 0x20: ANDB;  if (ModRM >= 0xC0u) Breg(V53_RM_B_IDX(ModRM)) = (BYTE)dst; else l_wb(ea, (BYTE)dst); break;
					case 0x28: SUBB;  if (ModRM >= 0xC0u) Breg(V53_RM_B_IDX(ModRM)) = (BYTE)dst; else l_wb(ea, (BYTE)dst); break;
					case 0x30: XORB;  if (ModRM >= 0xC0u) Breg(V53_RM_B_IDX(ModRM)) = (BYTE)dst; else l_wb(ea, (BYTE)dst); break;
					case 0x38: SUBB;  break;
					}
					break;
				}
				case 0x83:
				{
					const uint32_t ModRM = fast_f();
					uint32_t ea = 0;
					uint32_t dst = (ModRM >= 0xC0u) ? Wreg(V53_RM_W_IDX(ModRM)) : (ea = l_ea(ModRM), l_rw(ea));
					const uint32_t src = (WORD)((int16_t)((int8_t)fast_f()));
					if (ModRM >= 0xC0u) L_CLK(2); else if ((ModRM & 0x38u) == 0x38u) L_CLK((ea & 1u) ? 8 : 6); else L_CLK((ea & 1u) ? 11 : 7);
					switch (ModRM & 0x38u)
					{
					case 0x00: ADDW;  if (ModRM >= 0xC0u) Wreg(V53_RM_W_IDX(ModRM)) = (WORD)dst; else l_ww(ea, (WORD)dst); break;
					case 0x08: ORW;   if (ModRM >= 0xC0u) Wreg(V53_RM_W_IDX(ModRM)) = (WORD)dst; else l_ww(ea, (WORD)dst); break;
					case 0x10: ADDCW; if (ModRM >= 0xC0u) Wreg(V53_RM_W_IDX(ModRM)) = (WORD)dst; else l_ww(ea, (WORD)dst); break;
					case 0x18: SUBCW; if (ModRM >= 0xC0u) Wreg(V53_RM_W_IDX(ModRM)) = (WORD)dst; else l_ww(ea, (WORD)dst); break;
					case 0x20: ANDW;  if (ModRM >= 0xC0u) Wreg(V53_RM_W_IDX(ModRM)) = (WORD)dst; else l_ww(ea, (WORD)dst); break;
					case 0x28: SUBW;  if (ModRM >= 0xC0u) Wreg(V53_RM_W_IDX(ModRM)) = (WORD)dst; else l_ww(ea, (WORD)dst); break;
					case 0x30: XORW;  if (ModRM >= 0xC0u) Wreg(V53_RM_W_IDX(ModRM)) = (WORD)dst; else l_ww(ea, (WORD)dst); break;
					case 0x38: SUBW;  break;
					}
					break;
				}
				case 0xD1:
				{
					const uint32_t ModRM = fast_f();
					uint32_t ea = 0;
					const uint32_t val = (ModRM >= 0xC0u) ? Wreg(V53_RM_W_IDX(ModRM)) : (ea = l_ea(ModRM), l_rw(ea));
					m_EA = ea;
					L_CLK((ModRM >= 0xC0u) ? 2 : 7);
					sync_out();
					shift_rotate(val, ModRM, 1, true, true);
					sync_in();
					break;
				}
				case 0xF6:
				{
					const uint32_t ModRM = fast_f();
					uint32_t ea = 0;
					uint32_t tmp = (ModRM >= 0xC0u) ? Breg(V53_RM_B_IDX(ModRM)) : (ea = l_ea(ModRM), l_rb(ea));
					switch (ModRM & 0x38u)
					{
					case 0x00: tmp &= fast_f(); m_CarryVal = m_OverVal = m_AuxVal = 0; SetSZPF_Byte(tmp); L_CLK((ModRM >= 0xC0u) ? 4 : 11); break;
					case 0x10: if (ModRM >= 0xC0u) Breg(V53_RM_B_IDX(ModRM)) = (BYTE)(~tmp); else l_wb(ea, (BYTE)(~tmp)); L_CLK((ModRM >= 0xC0u) ? 2 : 16); break;
					case 0x18: { uint32_t dst = 0, src = tmp; SUBB; if (ModRM >= 0xC0u) Breg(V53_RM_B_IDX(ModRM)) = (BYTE)dst; else l_wb(ea, (BYTE)dst); } L_CLK((ModRM >= 0xC0u) ? 2 : 16); break;
					case 0x20: { uint32_t u = Breg(AL) * tmp; Wreg(AW) = (WORD)u; m_CarryVal = m_OverVal = (Breg(AH) != 0); L_CLK((ModRM >= 0xC0u) ? 8 : 12); } break;
					case 0x28: { int32_t r = int16_t(int8_t(Breg(AL))) * int8_t(tmp); Wreg(AW) = (WORD)r; mul_flags(Breg(AL), false); m_CarryVal = m_OverVal = (r != int8_t(Breg(AL))); L_CLK((ModRM >= 0xC0u) ? 8 : 12); } break;
					case 0x30: { uint32_t uresult, uresult2; sync_out(); if (tmp) DIVUB else { m_CarryVal = m_OverVal = 0; nec_interrupt(NEC_DIVIDE_VECTOR, BRK); } sync_in(); L_CLK((ModRM >= 0xC0u) ? 11 : 15); } break;
					case 0x38: { int32_t result, result2; sync_out(); if (tmp) DIVB else { m_CarryVal = m_OverVal = 0; nec_interrupt(NEC_DIVIDE_VECTOR, BRK); } sync_in(); L_CLK((ModRM >= 0xC0u) ? 17 : 20); } break;
					default: break;
					}
					break;
				}
				case 0xF7:
				{
					const uint32_t ModRM = fast_f();
					uint32_t ea = 0;
					uint32_t tmp = (ModRM >= 0xC0u) ? Wreg(V53_RM_W_IDX(ModRM)) : (ea = l_ea(ModRM), l_rw(ea));
					switch (ModRM & 0x38u)
					{
					case 0x00: { const uint8_t lo = fast_f(); const uint8_t hi = fast_f(); tmp &= uint16_t(lo | (hi << 8)); m_CarryVal = m_OverVal = m_AuxVal = 0; SetSZPF_Word(tmp); L_CLK((ModRM >= 0xC0u) ? 4 : 11); } break;
					case 0x10: if (ModRM >= 0xC0u) Wreg(V53_RM_W_IDX(ModRM)) = (WORD)(~tmp); else l_ww(ea, (WORD)(~tmp)); L_CLK((ModRM >= 0xC0u) ? 2 : 16); break;
					case 0x18: { uint32_t dst = 0, src = tmp; SUBW; if (ModRM >= 0xC0u) Wreg(V53_RM_W_IDX(ModRM)) = (WORD)dst; else l_ww(ea, (WORD)dst); } L_CLK((ModRM >= 0xC0u) ? 2 : 16); break;
					case 0x20: { uint32_t u = Wreg(AW) * tmp; Wreg(AW) = u & 0xFFFF; Wreg(DW) = u >> 16; m_CarryVal = m_OverVal = (Wreg(DW) != 0); L_CLK((ModRM >= 0xC0u) ? 12 : 16); } break;
					case 0x28: { int32_t r = int32_t(int16_t(Wreg(AW))) * int16_t(tmp); Wreg(AW) = (WORD)r; Wreg(DW) = uint32_t(r) >> 16; mul_flags(Wreg(AW), true); m_CarryVal = m_OverVal = (r != int16_t(Wreg(AW))); L_CLK((ModRM >= 0xC0u) ? 12 : 16); } break;
					case 0x30: { uint32_t uresult, uresult2; sync_out(); if (tmp) DIVUW else { m_CarryVal = m_OverVal = 0; nec_interrupt(NEC_DIVIDE_VECTOR, BRK); } sync_in(); L_CLK((ModRM >= 0xC0u) ? 19 : 23); } break;
					case 0x38: { int32_t result, result2; sync_out(); if (tmp) DIVW else { m_CarryVal = m_OverVal = 0; nec_interrupt(NEC_DIVIDE_VECTOR, BRK); } sync_in(); L_CLK((ModRM >= 0xC0u) ? 24 : 28); } break;
					default: break;
					}
					break;
				}
				case 0xCB:
					ip = l_pop();
					Sreg(PS) = l_pop();
					ps_base = uint32_t(Sreg(PS)) << 4;
					pf_rst = 1;
					L_CLK(16);
					break;
				case 0x9A:
				{
					const uint8_t l0 = fast_f(); const uint8_t h0 = fast_f();
					const uint8_t l1 = fast_f(); const uint8_t h1 = fast_f();
					l_push(Sreg(PS)); l_push(ip);
					ip = uint16_t(l0 | (h0 << 8));
					Sreg(PS) = uint16_t(l1 | (h1 << 8));
					ps_base = uint32_t(Sreg(PS)) << 4;
					pf_rst = 1;
					L_CLK((Wreg(SP) & 1u) ? 13 : 9);
					break;
				}
				case 0x90: L_CLK(3); break;
				case 0x40: case 0x41: case 0x42: case 0x43:
				case 0x44: case 0x45: case 0x46: case 0x47:
					{ IncWordReg(op & 7); L_CLK(2); } break;
				case 0x48: case 0x49: case 0x4A: case 0x4B:
				case 0x4C: case 0x4D: case 0x4E: case 0x4F:
					{ DecWordReg(op & 7); L_CLK(2); } break;
				case 0x50: case 0x51: case 0x52: case 0x53:
				case 0x54: case 0x55: case 0x56: case 0x57:
					{ l_push(Wreg(op & 7)); L_CLK(3); } break;
				case 0x58: case 0x59: case 0x5A: case 0x5B:
				case 0x5C: case 0x5D: case 0x5E: case 0x5F:
					{ Wreg(op & 7) = l_pop(); L_CLK(5); } break;
				case 0x70: case 0x71: case 0x72: case 0x73:
				case 0x74: case 0x75: case 0x76: case 0x77:
				case 0x78: case 0x79: case 0x7A: case 0x7B:
				case 0x7C: case 0x7D: case 0x7E: case 0x7F:
				{
					pf_rst = 1;
					const int8_t disp = (int8_t)fast_f();
					bool take = false;
					switch (op & 0x0Fu)
					{
					case 0x0: take = OF; break;
					case 0x1: take = !OF; break;
					case 0x2: take = CF; break;
					case 0x3: take = !CF; break;
					case 0x4: take = ZF; break;
					case 0x5: take = !ZF; break;
					case 0x6: take = (CF || ZF); break;
					case 0x7: take = !(CF || ZF); break;
					case 0x8: take = SF; break;
					case 0x9: take = !SF; break;
					case 0xA: take = PF; break;
					case 0xB: take = !PF; break;
					case 0xC: take = (SF != OF); break;
					case 0xD: take = (SF == OF); break;
					case 0xE: take = (ZF || (SF != OF)); break;
					case 0xF: take = !(ZF || (SF != OF)); break;
					}
					if (take) ip = (WORD)(ip + disp);
					L_CLK(3);
					break;
				}
				case 0xB0: case 0xB1: case 0xB2: case 0xB3:
				case 0xB4: case 0xB5: case 0xB6: case 0xB7:
					Breg(kBregMap[op & 7]) = fast_f(); L_CLK(2); break;
				case 0xB8: case 0xB9: case 0xBA: case 0xBB:
				case 0xBC: case 0xBD: case 0xBE: case 0xBF:
				{
					const uint8_t lo = fast_f();
					const uint8_t hi = fast_f();
					Wreg(op & 7) = uint16_t(lo | (hi << 8));
					L_CLK(2);
					break;
				}
				case 0xC3: ip = l_pop(); pf_rst = 1; L_CLK(10); break;
				case 0xE0: { const int8_t d = (int8_t)fast_f(); Wreg(CW)--; if (!ZF && Wreg(CW)) { ip = (WORD)(ip + d); L_CLK(6); } else L_CLK(3); break; }
				case 0xE1: { const int8_t d = (int8_t)fast_f(); Wreg(CW)--; if ( ZF && Wreg(CW)) { ip = (WORD)(ip + d); L_CLK(6); } else L_CLK(3); break; }
				case 0xE2: { const int8_t d = (int8_t)fast_f(); Wreg(CW)--; if (Wreg(CW))        { ip = (WORD)(ip + d); L_CLK(6); } else L_CLK(3); break; }
				case 0xE3: { const int8_t d = (int8_t)fast_f(); if (Wreg(CW) == 0)              { ip = (WORD)(ip + d); L_CLK(6); } else L_CLK(3); break; }
				case 0xE8:
				{
					const uint8_t lo = fast_f(); const uint8_t hi = fast_f();
					const int16_t d = (int16_t)(lo | (hi << 8));
					l_push(ip); ip = (WORD)(ip + d); pf_rst = 1; L_CLK(24);
					break;
				}
				case 0xE9:
				{
					const uint8_t lo = fast_f(); const uint8_t hi = fast_f();
					const int16_t d = (int16_t)(lo | (hi << 8));
					ip = (WORD)(ip + d); pf_rst = 1; L_CLK(15);
					break;
				}
				case 0xEB: { const int8_t d = (int8_t)fast_f(); ip = (WORD)(ip + d); L_CLK(12); break; }
				case 0x04: { uint32_t dst = Breg(AL), src = fast_f(); ADDB; Breg(AL) = (BYTE)dst; L_CLK(2); break; }
				case 0x24: { uint32_t dst = Breg(AL), src = fast_f(); ANDB; Breg(AL) = (BYTE)dst; L_CLK(2); break; }
				case 0x3C: { uint32_t dst = Breg(AL), src = fast_f(); SUBB; L_CLK(2); break; }
				case 0x3D:
				{
					const uint8_t lo = fast_f(); const uint8_t hi = fast_f();
					uint32_t dst = Wreg(AW), src = uint16_t(lo | (hi << 8)); SUBW; L_CLK(2);
					break;
				}
				case 0xF5: m_CarryVal = !CF; L_CLK(2); break;
				case 0xF8: m_CarryVal = 0; L_CLK(2); break;
				case 0xF9: m_CarryVal = 1; L_CLK(2); break;
				case 0xFC: SetDF(0); L_CLK(2); break;
				case 0xFD: SetDF(1); L_CLK(2); break;
				default:
					if (__builtin_expect(seg_ov, 0)) { m_seg_prefix = true; m_prefix_base = seg_ov_base; }
					sync_out();
					fast_dispatch(op);
					sync_in();
					if (__builtin_expect(seg_ov, 0)) m_seg_prefix = false;
					if (__builtin_expect(m_xa || m_fast_base == nullptr, 0))
					{
						do_prefetch();
						goto l_slow_path;
					}
					break;
				}
			}

			// Inline exact O(1) do_prefetch() using hoisted GPRs (eliminates ~91k bl/blr per frame!).
			if (__builtin_expect(pf_cnt < 0, 0))
			{
				const int32_t need = -pf_cnt;
				pf_cnt = 0;
				if (cur_cyc > need) cur_cyc -= need;
				else { icount -= need; cur_cyc = 0; }
			}
			if (pf_rst)
			{
				pf_cnt = 0;
				pf_rst = 0;
			}
			else
			{
				const int32_t room = m_prefetch_size - pf_cnt;
				if (room > 0 && cur_cyc > 0)
				{
					const int32_t fill = (cur_cyc < room) ? cur_cyc : room;
					cur_cyc -= fill;
					pf_cnt += fill;
				}
			}
		}
		#undef L_CLK
		sync_out();
		return;
	}
l_slow_path:
#endif
	while(m_icount>0)
	{
		if (__builtin_expect(m_icount <= m_soft_icount, 0))              // passed a (lazy) serial-clock tick: find the next
			soft_cut_update();
		if (__builtin_expect(m_brc_hz != 0, 0))
			m_instr_elapsed = m_slice_len - m_icount;   // for brc_sync(): when this instruction began
		m_prev_ip = m_ip;

		// Dispatch IRQ
		if (__builtin_expect(!m_io_retry && m_pending_irq && m_no_interrupt==0, 0))
		{
			if (m_pending_irq & NMI_IRQ)
				external_int();
			else if (m_IF)
				external_int();
		}

		// No interrupt allowed between last instruction and this one
		if (__builtin_expect(!m_io_retry && m_no_interrupt, 0))
			m_no_interrupt--;

		m_cur_cycles = 0;

		if (__builtin_expect(m_rep_params != 0, 0))
			cont_rep();
		else
		{
			// m_MF can't be cleared on the V33 (no BRKEM), so the 8080 table is never used
			V53_DISPATCH(fetchop());
		}
		do_prefetch();
	}
}

} // namespace v53

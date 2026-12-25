/* SPDX-License-Identifier: MIT
 * Included first: Windows's wchar_t has 16 bits, and FreeBSD's headers would make it 32. */
#define _WCHAR_T_DECLARED
typedef unsigned short wchar_t;

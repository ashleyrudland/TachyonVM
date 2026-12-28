#pragma once
// Old Linux UAPI headers use an empty struct before flexible array members.
// That struct takes a byte in C++, changing offsets and ioctl request sizes.
// Use the same C++ spelling as current linux/stddef.h on all header versions.
#include <linux/stddef.h>
#ifdef __DECLARE_FLEX_ARRAY
#undef __DECLARE_FLEX_ARRAY
#define __DECLARE_FLEX_ARRAY(T, member) T member[0]
#endif
#include <linux/kvm.h>
static_assert(sizeof(kvm_reg_list) == 8);
#ifdef __x86_64__
static_assert(sizeof(kvm_cpuid2) == 8 && sizeof(kvm_msrs) == 8 && sizeof(kvm_msr_list) == 4);
#endif

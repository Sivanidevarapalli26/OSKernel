/*
 * kernel.c - main kernel file (Assignment 1, CSE 597)
 * Copyright 2025 Ruslan Nikolaev <rnikola@psu.edu>
 */

#include <types.h>
#include <multiboot2.h>
#include <fb.h>
#include <apic.h>
#include <printf.h>

#define x86_MSR_APIC_LVT_MASKED         (1u << 16)
#define x86_MSR_APIC_LVT_PERIODIC       (1u << 17)   /* periodic mode */

#define x86_TIMER_VEC 0xFE    /* not from 0-31 and 255(spurious) */

#define DIVIDE_128     0x0A  /* divide config for 128 = 1010 */
#define COUNT     41943u  /* for more frequent ~10ms */

/* page alignment */
static inline uint64_t page_align(uint64_t x) { 
    return (x + 4095) & ~4095ULL;
}

/* Loading  CR3 with the physical address of your PML4 */
static inline void write_cr3(uint64_t cr3_value) { 
    /* cr3_value is physical address of PML4 */
    asm volatile ("mov %0, %%cr3" :: "r"(cr3_value) : "memory");
}

/* Zero block of memory byte by byte. */
static inline void zero_mb(void *ptr, uint64_t nbytes) {
	uint8_t *p = (uint8_t *)ptr;
	while (nbytes>0){
         *p++ = 0;
         nbytes--;
    }
}

/* function for allocating pages using pointer address and
 count of pages in that level*/
static inline void *page_alloc(uint8_t **tmp_ptr, uint64_t pages) {
	uint8_t *p = (uint8_t *) page_align((uint64_t)(*tmp_ptr));
	*tmp_ptr  = p + pages * 4096ULL;
	zero_mb(p, pages * 4096ULL); /* for zeroing out every entry with 0 initially */
	return p;
}

/* IDT */
struct gate_descriptor {
    unsigned long gd_looffset:16;   /* gate offset(lsb) */
    unsigned long gd_selector:16;   /* gate segment selector */
    unsigned long gd_ist:3;         /* IST select */
    unsigned long gd_xx1:5;         /* reserved */
    unsigned long gd_type:5;        /* segment type*/
    unsigned long gd_dpl:2;         /* segment descriptor priority level */
    unsigned long gd_p:1;           /* segment descriptor present */
    unsigned long gd_hioffset:48;   /* gate offset(msb) */
    unsigned long gd_xx2:8;         /* reserved */
    unsigned long gd_zero:5;        /* must be zero */
    unsigned long gd_xx3:19;        /* reserved */
} __attribute__((packed));


static struct gate_descriptor idt[256] __attribute__((aligned(16)));

/* To initialize each vector for IDT */
static void x86_fillgate(int num, void *fun, int ist) {
    struct gate_descriptor *gd = &idt[num];

    gd->gd_hioffset = (unsigned long)fun >> 16;
    gd->gd_looffset = (unsigned long)fun & 0xFFFFUL;

    gd->gd_selector = 0x10;    /* 64-bit cs selector */
    gd->gd_ist      = ist;    
    gd->gd_type     = 14;      
    gd->gd_dpl      = 0;       
    gd->gd_p        = 1;    

    gd->gd_zero = 0;
    gd->gd_xx1  = 0;
    gd->gd_xx2  = 0;
    gd->gd_xx3  = 0;
}

/* 80-bit pointer for loading IDT */
struct region_descriptor {
    unsigned short rd_limit;
    unsigned long  rd_base;
} __attribute__((packed)); /* packed to avoid padding */


extern void default_trap(void);
extern void amd64_lidt(struct region_descriptor *rd);
extern void timer_apic(void);

void default_trap_func(void) {
    printf("CPU Exception/Trap raised.\nHalting now..\n");
    while(1) { asm volatile("hlt"); }
}

/* Initializing LAPIC timer */
void timer_apic_init(void){
    x86_lapic_enable();

    x86_fillgate(x86_TIMER_VEC, (void*)timer_apic, 0);
    x86_lapic_write(X86_LAPIC_TIMER_DIVIDE, DIVIDE_128);

    unsigned int lvt;
    lvt  = (unsigned int)x86_TIMER_VEC | x86_MSR_APIC_LVT_PERIODIC;
    x86_lapic_write(X86_LAPIC_TIMER, lvt);
    x86_lapic_write(X86_LAPIC_TIMER_INIT,   COUNT);
}

extern void task_init(void *tcb, void *entry, void *stack);
extern void task_start(void* tcb);

typedef struct {
    uint8_t tcb_mem[4096];  /*  size = 4096 bytes */
}tcb_t;

volatile void *curr_task = NULL; /* To point TCB pointer to curr task */
static tcb_t *tcb_t0, *tcb_t1;
static uint8_t *base_stack0,*base_stack1;

void task1(void){
    size_t count = 0;
    while(1) {
        if ((count++ % 500000000ULL) == 0) {
            fb_status_update(0);  /* for task_id = 0 */
        }
   }
}

void task2(void){
    size_t count = 0;
    while(1) {
        if ((count++ % 500000000ULL) == 0) {
            fb_status_update(1);  /* for task_id = 1 */
        }
   }
}

void timer_apic_handler(void) {
    /* Corner case: If timer starts even if task wasn't started yet.
     * Only EOI will be done with acknowledgement. */
    if(curr_task == NULL) {
        x86_lapic_write(X86_LAPIC_EOI, 0);
        return;
    }
    
    if(curr_task == (void*)tcb_t0) {
        curr_task = (void*)tcb_t1; /* Switch to other task t1 */
    }
    else {
       curr_task = (void*)tcb_t0; /* Switch to other task t0*/
   }
    x86_lapic_write(X86_LAPIC_EOI, 0);
}


/* Multiboot2 header */
struct multiboot_info {
	uint32_t total_size;
	uint32_t pad;
};

/* Locate the framebuffer address */
void *find_fb(struct multiboot_info *info)
{
	struct multiboot_tag *curr = (struct multiboot_tag *) (info + 1);
	while (curr->type != MULTIBOOT_TAG_TYPE_END) {
		if (curr->type == MULTIBOOT_TAG_TYPE_FRAMEBUFFER) {
			struct multiboot_tag_framebuffer *fb =
				(struct multiboot_tag_framebuffer *) curr;
			if (fb->common.framebuffer_type == MULTIBOOT_FRAMEBUFFER_TYPE_RGB
					&& fb->common.framebuffer_bpp == 32
					&& fb->common.framebuffer_width == 800
					&& fb->common.framebuffer_height == 600
					&& fb->common.framebuffer_pitch == 3200) {
				return (void *) fb->common.framebuffer_addr;
			}
		}
		curr = (struct multiboot_tag *) /* next tag, 8-byte aligned */
			(((uintptr_t) curr + curr->size + 7ULL) & ~7ULL);
	}
	return NULL;
}

void kernel_start(struct multiboot_info *info, void *free_mem_base)
{
	fb_init(find_fb(info), 800, 600);
	//printf("A\n");
    /* Setting up 4-level page table with PT, PD, PDP, PML4.
     * Starting page-table memory right after 2 MiB( kernel_entry.S). */
	uint8_t *mem = (uint8_t *) page_align((uint64_t)free_mem_base);
	uint8_t *memptr = mem;

	/* Calculating for 4 GB, we take 1048576 physical pages like below
	   - PT pages: 2048
	   - PD pages: 4
	   - PDP pages: 1
	   - PML4 pages: 1
	   Total of 2054 pages = 8413184 bytes which is > 8 MiB as required).*/
	//printf("B\n");
	uint64_t *pt_pool = (uint64_t *) page_alloc(&memptr, 2048); /* 2048 PT pages */
	uint64_t *pd_pool = (uint64_t *) page_alloc(&memptr, 4);    /* 4 PD pages   */
	uint64_t *pdp     = (uint64_t *) page_alloc(&memptr, 1);    /* 1 PDP page   */
	uint64_t *pml4    = (uint64_t *) page_alloc(&memptr, 1);    /* 1 PML4 page  */

    /* Only using two bits per assignment
     * For notation purpose, P - Present bit, W - Writable bit with non-zero       values */
	const uint64_t P  = 1ULL;         
	const uint64_t W  = 2ULL;         
	const uint64_t PW = (P | W);      

	/* PTs:
     * 1048576/512 = 2048 PT pages */
	uint64_t phys = 0; /* physical address starts at 0 */
	for (uint64_t t = 0; t < 2048; ++t) { 
        /* t is t-th PT page inside PT pool */ 
		uint64_t *pt = (uint64_t *) ((uint8_t *)pt_pool + t * 4096ULL); /* 8-byte */
		for (uint64_t i = 0; i < 512; ++i) { /* entries */
			pt[i] = phys | PW;               /* phys frame base + P|W (no other bits) */
			phys += 4096ULL;                 /* for next 4KiB frame */
		}
	}
	//printf("PT done\n");

	/* PDs:
     * 2048/512 = 4 PD pages  */
	uint64_t *pd = (uint64_t *) ((uint8_t *)pd_pool);
    for(uint64_t j=0; j< 2048; ++j) {
        uint64_t pt_phys = (uint64_t)((uint8_t *)pt_pool + j * 4096ULL);
        pd[j] = pt_phys | PW;
    }

	/* PDP: */
	for (uint64_t i = 0; i < 512; ++i) {
		if (i < 4) {
			uint64_t pd_phys = (uint64_t) ((uint8_t *)pd_pool + i * 4096ULL);
			pdp[i] = pd_phys | PW;
		} else {
			pdp[i] = 0;
		}
	}

	/* PML4: */
	for (uint64_t i = 0; i < 512; ++i) pml4[i] = 0;
	pml4[0] = ((uint64_t) pdp) | PW;

	/* Loading CR3 with PML4 address */
	//printf("C\n");
	write_cr3((uint64_t) pml4);
	printf("Loaded the page table\n");

    zero_mb(idt, sizeof(idt)); /* Loading IDT */

    /* First 32 vectors are CPU exceptions*/
    for (int v = 0; v < 32; v++) {
        x86_fillgate(v, (void*)default_trap, 0);
    }

    /* Packed 80-bit pointer loaded by amd64_lidt */
    struct region_descriptor idtr;
    idtr.rd_limit = (unsigned long)(sizeof(idt) - 1);
    idtr.rd_base  = (unsigned long)(uintptr_t)idt;
    amd64_lidt(&idtr);

    //printf("Interrupt Descriptor Table(IDT) loaded.\n");

    /* 4KiB TCB & stack for both tasks t0, t1 */
    tcb_t0 = (tcb_t *) page_alloc(&memptr, 1);
    tcb_t1 = (tcb_t *) page_alloc(&memptr, 1);

    base_stack0 = (uint8_t *) page_alloc(&memptr, 1);
    base_stack1 = (uint8_t *) page_alloc(&memptr, 1);
    task_init((void *)tcb_t0, (void *)task1, base_stack0+4096);
    task_init((void *)tcb_t1, (void *)task2, base_stack1+4096);
    /* For 2.2 exception message */
    //*((volatile char *)0xFFFFFFFFFFFFFFFFULL) = 0;

    //printf("Local APIC timer(periodic) is being initialized.... \n");
    timer_apic_init();

    asm volatile("sti"); /* Interrupts are enabled */
    task_start((void *)tcb_t0);

	while (1) {} /* Never return! */
}


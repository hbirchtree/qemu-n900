/*
 * Kernel module for NITDroid: the network as "wlan0".
 *
 * NITDroid's kernel sets up the SMC91C111 Ethernet chip of the N900's
 * development boards, which QEMU has, too, but comes without its driver.
 * This one takes the place of the driver for Wi-Fi, wl12xx.ko, which Android
 * loads and unloads when Wi-Fi is turned on and off.
 *
 * This is for the kernel 2.6.28.NIT.07 and nothing else. It does without
 * kernel headers: the offsets below are those of that kernel's structures.
 * Its modules have no checksums of them.
 */

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;

#define NULL ((void *)0)

/* struct module */
#define MODULE_SIZE         384
#define MODULE_NAME         12
#define MODULE_INIT         180
#define MODULE_EXIT         260

/* struct net_device */
#define DEV_STATS           80
#define DEV_ADDRESS         312
#define DEV_TRANSMIT        416
#define DEV_OPEN            512
#define DEV_STOP            516

/* The first fields of struct net_device_stats */
struct stats {
    u32 rx_packets, tx_packets, rx_bytes, tx_bytes;
};

/* struct sk_buff */
#define SKB_LENGTH          84
#define SKB_PROTOCOL        106
#define SKB_DATA            160

#define FIELD(type, p, offset) (*(type *)((char *)(p) + (offset)))

void *alloc_netdev_mq(int priv, const char *name, void (*setup)(void *),
                      u32 queues);
void free_netdev(void *dev);
void ether_setup(void *dev);
int register_netdev(void *dev);
void unregister_netdev(void *dev);
void *__netdev_alloc_skb(void *dev, u32 length, u32 gfp);
void *skb_put(void *skb, u32 length);
void *skb_pull(void *skb, u32 length);
u16 eth_type_trans(void *skb, void *dev);
int netif_rx(void *skb);
void dev_kfree_skb_any(void *skb);
void *__arm_ioremap(u32 address, u32 size, u32 type);
void __iounmap(volatile void *p);
int request_irq(u32 irq, int (*handler)(int, void *), u32 flags,
                const char *name, void *data);
void free_irq(u32 irq, void *data);
int printk(const char *fmt, ...);

#define GFP_ATOMIC          0x20
#define IRQ_HANDLED         1
#define TRIGGER_RISING      1
#define ENODEV              19
#define ENOMEM              12

/* Where the N900 has the chip: chip select 1 and GPIO 54 */
#define CHIP_ADDRESS        0x01000000
#define CHIP_IRQ            (160 + 54)

/* Registers, in four banks; only 16-bit access */
#define BANK                0x0e
#define BANK_ID             0x3300
/* Bank 0 */
#define TCR                 0x00
#define TCR_ENABLE          0x0081  /* and pad short packets */
#define RCR                 0x04
#define RCR_RESET           0x8000
#define RCR_ENABLE          0x0304  /* without checksum; all multicast */
/* Bank 1 */
#define ADDRESS             0x04
#define CONTROL             0x0c
#define CONTROL_AUTO_FREE   0x1a10  /* packets that were sent */
/* Bank 2 */
#define COMMAND             0x00
#define COMMAND_ALLOCATE    0x0020
#define COMMAND_RESET       0x0040
#define COMMAND_DROP        0x0080  /* oldest received packet */
#define COMMAND_SEND        0x00c0
#define PACKET              0x02    /* and allocated one, or 0x8000 */
#define FIFO                0x04    /* 0x8000: nothing received */
#define POINTER             0x06
#define POINTER_WRITE       0x4000
#define POINTER_READ        0xe000
#define DATA                0x08
#define INTERRUPT           0x0c    /* state or acknowledge, and mask */
#define INTERRUPT_RECEIVE   0x0001
#define INTERRUPT_OVERRUN   0x0010
#define INTERRUPT_MASK      ((INTERRUPT_RECEIVE | INTERRUPT_OVERRUN) << 8)

static volatile void *chip;
static void *net;

static u16 get(u32 reg)
{
    return *(volatile u16 *)(chip + reg);
}

static void set(u32 reg, u16 value)
{
    *(volatile u16 *)(chip + reg) = value;
}

static u32 irq_save(void)
{
    u32 flags;

    asm volatile("mrs %0, cpsr\n cpsid i" : "=r"(flags) : : "memory", "cc");
    return flags;
}

static void irq_restore(u32 flags)
{
    asm volatile("msr cpsr_c, %0" : : "r"(flags) : "memory", "cc");
}

static void receive(void)
{
    struct stats *stats = &FIELD(struct stats, net, DEV_STATS);

    while (!(get(FIFO) & 0x8000)) {
        u32 status, length;
        void *skb;

        set(POINTER, POINTER_READ);
        status = get(DATA);
        length = (get(DATA) & 0x7ff) - 6 + (status >> 12 & 1);
        /* Two more bytes in front align what follows the Ethernet header */
        skb = length <= 1518 ? __netdev_alloc_skb(net, length + 4, GFP_ATOMIC)
                             : NULL;
        if (skb) {
            u16 *p = skb_put(skb, length + 2);

            skb_pull(skb, 2);
            p++;
            for (u32 i = 0; i < length; i += 2) {
                *p++ = get(DATA);
            }
            stats->rx_packets++;
            stats->rx_bytes += length;
            FIELD(u16, skb, SKB_PROTOCOL) = eth_type_trans(skb, net);
            netif_rx(skb);
        }
        set(COMMAND, COMMAND_DROP);
    }
}

static int interrupt(int irq, void *data)
{
    u32 flags = irq_save();

    /* It is the edge that interrupts, so leave nothing pending */
    while (get(INTERRUPT) & (INTERRUPT_RECEIVE | INTERRUPT_OVERRUN)) {
        set(INTERRUPT, INTERRUPT_MASK | INTERRUPT_OVERRUN);
        receive();
    }
    irq_restore(flags);
    return IRQ_HANDLED;
}

static int transmit(void *skb, void *dev)
{
    struct stats *stats = &FIELD(struct stats, net, DEV_STATS);
    u32 length = FIELD(u32, skb, SKB_LENGTH);
    u8 *p = FIELD(u8 *, skb, SKB_DATA);
    u32 flags = irq_save();

    set(COMMAND, COMMAND_ALLOCATE);
    if (get(PACKET) & 0x8000) {
        /* Received packets fill the chip; the next free place is ours */
        receive();
    }
    if (!(get(PACKET) & 0x8000)) {
        set(PACKET, get(PACKET) >> 8);
        set(POINTER, POINTER_WRITE);
        set(DATA, 0);
        set(DATA, (length & ~1) + 6);
        for (u32 i = 0; i + 1 < length; i += 2) {
            set(DATA, p[i] | p[i + 1] << 8);
        }
        set(DATA, length & 1 ? 0x2000 | p[length - 1] : 0);
        set(COMMAND, COMMAND_SEND);
        stats->tx_packets++;
        stats->tx_bytes += length;
    }
    irq_restore(flags);
    dev_kfree_skb_any(skb);
    return 0;
}

static void select_bank(u32 bank)
{
    set(BANK, bank);
}

static void reset(void)
{
    select_bank(0);
    set(RCR, RCR_RESET);
    set(RCR, 0);
    set(TCR, 0);
    select_bank(1);
    set(CONTROL, CONTROL_AUTO_FREE);
    select_bank(2);
    set(INTERRUPT, 0);
    set(COMMAND, COMMAND_RESET);
}

static int open(void *dev)
{
    int err = request_irq(CHIP_IRQ, interrupt, TRIGGER_RISING, "wlan0", dev);

    if (!err) {
        reset();
        set(INTERRUPT, INTERRUPT_MASK);
        select_bank(0);
        set(TCR, TCR_ENABLE);
        set(RCR, RCR_ENABLE);
        select_bank(2);
    }
    return err;
}

static int stop(void *dev)
{
    reset();
    free_irq(CHIP_IRQ, dev);
    return 0;
}

static int init(void)
{
    int err = -ENOMEM;

    chip = __arm_ioremap(CHIP_ADDRESS, 4096, 0);
    if (!chip) {
        return -ENOMEM;
    }
    if ((get(BANK) & 0xff00) != BANK_ID) {
        err = -ENODEV;          /* QEMU was started without a network */
        goto unmap;
    }
    net = alloc_netdev_mq(0, "wlan%d", ether_setup, 1);
    if (!net) {
        goto unmap;
    }
    reset();
    select_bank(1);
    for (int i = 0; i < 3; i++) {
        FIELD(u16, net, DEV_ADDRESS + 2 * i) = get(ADDRESS + 2 * i);
    }
    select_bank(2);
    FIELD(void *, net, DEV_OPEN) = open;
    FIELD(void *, net, DEV_STOP) = stop;
    FIELD(void *, net, DEV_TRANSMIT) = transmit;
    err = register_netdev(net);
    if (!err) {
        return 0;
    }
    free_netdev(net);
unmap:
    __iounmap(chip);
    return err;
}

static void exit(void)
{
    unregister_netdev(net);
    free_netdev(net);
    __iounmap(chip);
}

#define INFO(name, text) \
    __attribute__((section(".modinfo"), used)) \
    static const char info_##name[] = #name "=" text

INFO(license, "GPL");
INFO(depends, "");
INFO(vermagic, "2.6.28.NIT.07 preempt mod_unload ARMv7 ");

__attribute__((section(".gnu.linkonce.this_module"), used, aligned(64)))
struct {
    char before_name[MODULE_NAME];
    char name[MODULE_INIT - MODULE_NAME];
    int (*init)(void);
    char before_exit[MODULE_EXIT - MODULE_INIT - 4];
    void (*exit)(void);
    char rest[MODULE_SIZE - MODULE_EXIT - 4];
} __this_module = {
    .name = "wl12xx",         /* for rmmod */
    .init = init,
    .exit = exit,
};

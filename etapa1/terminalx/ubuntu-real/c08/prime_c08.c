// SPDX-License-Identifier: GPL-2.0
/* Prime C08. PCI renderer for Mundo X, Linux 6.8 amd64. The device completes
 * on return from its doorbell. The driver owns both DMA regions and never
 * accepts register offsets or physical addresses from a client. */
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/dma-mapping.h>
#include <linux/miscdevice.h>
#include <linux/mutex.h>
#include <linux/uaccess.h>
#include <linux/kref.h>
#include "prime_c08.h"
#include "c08_gpu_protocol.h"

struct prime_gpu {
    struct miscdevice node;
    struct mutex lock;
    struct kref refs;
    struct pci_dev *pdev;
    void __iomem *bar;
    void *verts, *pixels;
    dma_addr_t va, pa;
    size_t allocated;
    struct prime_info info;
    u32 shadow[9];
    bool valid, dead;
};
#define GEOMETRY_BYTES (sizeof(struct prime_vertex) * PRIME_C08_MAX_VERTICES)
static_assert(sizeof(struct prime_vertex)==20);
static_assert(PRIME_C08_MAX_VERTICES==RWGPU_MAX_VERTICES);
static_assert(PRIME_C08_MAX_WIDTH==RWGPU_MAX_WIDTH && PRIME_C08_MAX_HEIGHT==RWGPU_MAX_HEIGHT);

static void prime_drop(struct kref *ref)
{
    kfree(container_of(ref, struct prime_gpu, refs));
}
static int prime_open(struct inode *inode, struct file *file)
{
    struct prime_gpu *g=container_of(file->private_data,struct prime_gpu,node);
    kref_get(&g->refs);
    file->private_data=g;
    return nonseekable_open(inode,file);
}
static int prime_release(struct inode *inode, struct file *file)
{
    struct prime_gpu *g=file->private_data;
    kref_put(&g->refs,prime_drop);
    return 0;
}
static u32 reg_read(struct prime_gpu *g,unsigned reg)
{
    return readl(g->bar+reg);
}
static void reg_write(struct prime_gpu *g,unsigned reg,u32 val)
{
    writel(val,g->bar+reg);
    ++g->info.register_writes;
}
static int prime_frame(struct prime_gpu *g,struct prime_draw *d)
{
    static const u32 regs[]={
        RWGPU_REG_OFFSET_LO,RWGPU_REG_OFFSET_HI,RWGPU_REG_AUX_LO,RWGPU_REG_AUX_HI,
        RWGPU_REG_LENGTH,RWGPU_REG_LENGTH_HI,RWGPU_REG_WIDTH,RWGPU_REG_HEIGHT,RWGPU_REG_CLEAR_RGBA
    };
    struct device *dev=&g->pdev->dev;
    const u64 before=g->info.register_writes;
    u32 size, bytes, ticket, i, values[ARRAY_SIZE(regs)];
    if (!d->count || d->count%3 || d->count>PRIME_C08_MAX_VERTICES ||
        !d->width || d->width>PRIME_C08_MAX_WIDTH || !d->height ||
        d->height>PRIME_C08_MAX_HEIGHT || d->flags) return -EINVAL;
    size=d->width*d->height*4;
    bytes=d->count*sizeof(struct prime_vertex);
    if (d->capacity<size) return -ENOSPC;
    if (!access_ok(u64_to_user_ptr(d->pixels),size)) return -EFAULT;
    if (copy_from_user(g->verts,u64_to_user_ptr(d->vertices),bytes)) return -EFAULT;
    if (size>g->allocated) {
        dma_addr_t new_pa;
        size_t requested=PAGE_ALIGN(size);
        void *fresh=dma_alloc_coherent(dev,requested,&new_pa,GFP_KERNEL);
        if (!fresh) return -ENOMEM;
        if (g->pixels) dma_free_coherent(dev,g->allocated,g->pixels,g->pa);
        g->pixels=fresh; g->pa=new_pa; g->allocated=requested;
        g->valid=false;
    }
    values[0]=lower_32_bits(g->va); values[1]=upper_32_bits(g->va);
    values[2]=lower_32_bits(g->pa); values[3]=upper_32_bits(g->pa);
    values[4]=bytes; values[5]=0;
    values[6]=d->width; values[7]=d->height; values[8]=d->clear_rgba;
    ticket=reg_read(g,RWGPU_REG_COMPLETED)+1;
    if (!ticket) ticket=1;
    dma_wmb();
    for(i=0;i<ARRAY_SIZE(regs);i++) {
        if (!g->valid || g->shadow[i]!=values[i]) reg_write(g,regs[i],values[i]);
        g->shadow[i]=values[i];
    }
    if (g->info.caps & RWGPU_CAP_LAPLACE_FRAME) {
        reg_write(g,RWGPU_REG_LAPLACE_FRAME,ticket);
    } else {
        reg_write(g,RWGPU_REG_TICKET,ticket);
        reg_write(g,RWGPU_REG_DOORBELL,RWGPU_DRAW_READBACK);
    }
    if (reg_read(g,RWGPU_REG_COMPLETED)!=ticket || reg_read(g,RWGPU_REG_STATUS)!=RWGPU_OK ||
        reg_read(g,RWGPU_REG_RESULT_LO)!=size || reg_read(g,RWGPU_REG_RESULT_HI)) {
        g->valid=false; ++g->info.errors;
        return -EIO;
    }
    dma_rmb();
    g->valid=true;
    ++g->info.draws;
    d->ticket=ticket;
    d->writes=(u32)(g->info.register_writes-before);
    if (copy_to_user(u64_to_user_ptr(d->pixels),g->pixels,size)) return -EFAULT;
    return 0;
}
static long prime_ioctl(struct file *file,unsigned int op,unsigned long arg)
{
    struct prime_gpu *g=file->private_data;
    void __user *p=(void __user *)arg;
    struct prime_draw d;
    int rc;
    if (op!=PRIME_C08_INFO && op!=PRIME_C08_DRAW) return -ENOTTY;
    if (op==PRIME_C08_DRAW && copy_from_user(&d,p,sizeof(d))) return -EFAULT;
    if (mutex_lock_interruptible(&g->lock)) return -ERESTARTSYS;
    if (g->dead) rc=-ENODEV;
    else if (op==PRIME_C08_INFO) {
        g->info.mode_width=reg_read(g,RWGPU_REG_MODE_WIDTH);
        g->info.mode_height=reg_read(g,RWGPU_REG_MODE_HEIGHT);
        rc=copy_to_user(p,&g->info,sizeof(g->info)) ? -EFAULT : 0;
    } else {
        rc=prime_frame(g,&d);
        if (!rc && copy_to_user(p,&d,sizeof(d))) rc=-EFAULT;
    }
    mutex_unlock(&g->lock);
    return rc;
}
static const struct file_operations prime_fops={
    .owner=THIS_MODULE,.open=prime_open,.release=prime_release,
    .unlocked_ioctl=prime_ioctl,.llseek=no_llseek,
};
static int prime_probe(struct pci_dev *pdev,const struct pci_device_id *id)
{
    struct prime_gpu *g;
    int rc=pcim_enable_device(pdev);
    if (rc) return rc;
    if (!(pci_resource_flags(pdev,1)&IORESOURCE_MEM) ||
        pci_resource_len(pdev,1)!=RWGPU_BAR_BYTES) return -ENODEV;
    rc=pcim_iomap_regions(pdev,BIT(1),"prime_c08");
    if (rc) return rc;
    rc=dma_set_mask_and_coherent(&pdev->dev,DMA_BIT_MASK(64));
    if (rc) return rc;
    g=kzalloc(sizeof(*g),GFP_KERNEL);
    if (!g) return -ENOMEM;
    kref_init(&g->refs);
    mutex_init(&g->lock);
    g->pdev=pdev;
    g->bar=pcim_iomap_table(pdev)[1];
    rc=-ENODEV;
    if (!g->bar || reg_read(g,RWGPU_REG_MAGIC)!=RWGPU_MAGIC ||
        reg_read(g,RWGPU_REG_ABI)!=RWGPU_ABI ||
        reg_read(g,RWGPU_REG_FORMAT)!=sizeof(struct prime_vertex)) goto fail;
    g->info.api=PRIME_C08_API;
    g->info.caps=reg_read(g,RWGPU_REG_CAPS);
    g->info.max_vertices=PRIME_C08_MAX_VERTICES;
    g->info.max_width=PRIME_C08_MAX_WIDTH;
    g->info.max_height=PRIME_C08_MAX_HEIGHT;
    g->info.vram=reg_read(g,RWGPU_REG_LOGICAL_LO) | ((u64)reg_read(g,RWGPU_REG_LOGICAL_HI)<<32);
    if (!(g->info.caps & RWGPU_CAP_DRAW_READBACK)) {
        dev_warn(&pdev->dev,"C08 renderer unavailable on this host\n");
        goto fail;
    }
    pci_set_master(pdev);
    if (!reg_read(g,RWGPU_REG_BUS_MASTER)) goto clear;
    g->verts=dma_alloc_coherent(&pdev->dev,GEOMETRY_BYTES,&g->va,GFP_KERNEL);
    if (!g->verts) { rc=-ENOMEM; goto clear; }
    g->node.minor=MISC_DYNAMIC_MINOR;
    g->node.name="prime-c08";
    g->node.parent=&pdev->dev;
    g->node.fops=&prime_fops;
    g->node.mode=0600;
    rc=misc_register(&g->node);
    if (rc) {
        dma_free_coherent(&pdev->dev,GEOMETRY_BYTES,g->verts,g->va);
        goto clear;
    }
    pci_set_drvdata(pdev,g);
    dev_info(&pdev->dev,"Prime C08 renderer ready, caps=%x\n",g->info.caps);
    return 0;
clear:
    pci_clear_master(pdev);
fail:
    kref_put(&g->refs,prime_drop);
    return rc;
}
static void prime_remove(struct pci_dev *pdev)
{
    struct prime_gpu *g=pci_get_drvdata(pdev);
    misc_deregister(&g->node);
    mutex_lock(&g->lock);
    g->dead=true;
    pci_clear_master(pdev);
    if (g->pixels) dma_free_coherent(&pdev->dev,g->allocated,g->pixels,g->pa);
    dma_free_coherent(&pdev->dev,GEOMETRY_BYTES,g->verts,g->va);
    mutex_unlock(&g->lock);
    kref_put(&g->refs,prime_drop);
}
static const struct pci_device_id prime_ids[]={
    { PCI_DEVICE(RWGPU_VENDOR_ID,RWGPU_DEVICE_ID) }, {}
};
MODULE_DEVICE_TABLE(pci,prime_ids);
static struct pci_driver prime_driver={
    .name="prime_c08",.id_table=prime_ids,.probe=prime_probe,.remove=prime_remove,
};
module_pci_driver(prime_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Prime C08 3D, synchronous DMA for Mundo X");

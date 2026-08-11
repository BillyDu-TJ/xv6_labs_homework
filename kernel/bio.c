// Buffer cache.
//
// The buffer cache is a linked list of buf structures holding
// cached copies of disk block contents.  Caching disk blocks
// in memory reduces the number of disk reads and also provides
// a synchronization point for disk blocks used by multiple processes.
//
// Interface:
// * To get a buffer for a particular disk block, call bread.
// * After changing buffer data, call bwrite to write it to disk.
// * When done with the buffer, call brelse.
// * Do not use the buffer after calling brelse.
// * Only one process at a time can use a buffer,
//     so do not keep them longer than necessary.


#include "types.h"
#include "param.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "riscv.h"
#include "defs.h"
#include "fs.h"
#include "buf.h"

#define NBUCKET 13

struct {
  struct buf buf[NBUF];
  struct {
    struct spinlock lock;
    struct buf head;
  } buckets[NBUCKET];
} bcache;

extern uint ticks;

void
binit(void)
{
  struct buf *b;

  for(int i = 0; i < NBUCKET; ++i) {
    initlock(&bcache.buckets[i].lock, "bcache_bucket");
    bcache.buckets[i].head.prev = &bcache.buckets[i].head;
    bcache.buckets[i].head.next = &bcache.buckets[i].head;
  }

  for(b = bcache.buf; b < bcache.buf+NBUF; b++){
    b->next = bcache.buckets[0].head.next;
    b->prev = &bcache.buckets[0].head;
    initsleeplock(&b->lock, "buffer");
    b->timestamp = 0;
    bcache.buckets[0].head.next->prev = b;
    bcache.buckets[0].head.next = b;
  }
}

// Look through buffer cache for block on device dev.
// If not found, allocate a buffer.
// In either case, return locked buffer.
static struct buf*
bget(uint dev, uint blockno)
{
  struct buf *b;
  int id = blockno % NBUCKET;

  retry:

  acquire(&bcache.buckets[id].lock);

  // Is the block already cached?
  for(b = bcache.buckets[id].head.next; b != &bcache.buckets[id].head; b = b->next){
    if(b->dev == dev && b->blockno == blockno){
      b->refcnt++;
      release(&bcache.buckets[id].lock);
      acquiresleep(&b->lock);
      return b;
    }
  }

  // Not cached.
  // Recycle the least recently used (LRU) unused buffer.
  release(&bcache.buckets[id].lock);
  struct buf *victim = 0;
  int victim_id = -1;
  uint min_timestamp = 0xffffffff;

  for (int i = 0; i < NBUCKET; i++) {
    acquire(&bcache.buckets[i].lock);

    for(b = bcache.buckets[i].head.prev; b != &bcache.buckets[i].head; b = b->prev){
      if(b->refcnt == 0 && b->timestamp < min_timestamp) {
        victim = b;
        victim_id = i;
        min_timestamp = b->timestamp;
      }
    }

    release(&bcache.buckets[i].lock);
  }

    if (!victim) {
      panic("bget: no buffers");
    }

  // double check if victim  
  acquire(&bcache.buckets[victim_id].lock);
  if (victim->refcnt != 0) {
    release(&bcache.buckets[victim_id].lock);
    goto retry;
  }
  victim->refcnt = 1;
  victim->next->prev = victim->prev;
  victim->prev->next = victim->next;

  release(&bcache.buckets[victim_id].lock);

  // upload victim to target bucket
  acquire(&bcache.buckets[id].lock);

  for(b = bcache.buckets[id].head.next; b != &bcache.buckets[id].head; b = b->next) {
    if (b->dev == dev && b->blockno == blockno) {
      victim->next = bcache.buckets[id].head.next;
      victim->prev = &bcache.buckets[id].head;
      bcache.buckets[id].head.next->prev = victim;
      bcache.buckets[id].head.next = victim;

      victim->refcnt = 0;
      
      b->refcnt++;

      release(&bcache.buckets[id].lock);
      acquiresleep(&b->lock);
      return b;
    }
  }
  victim->dev = dev;
  victim->blockno = blockno;
  victim->valid = 0;
  victim->refcnt = 1;
  
  victim->next = bcache.buckets[id].head.next;
  victim->prev = &bcache.buckets[id].head;
  bcache.buckets[id].head.next->prev = victim;
  bcache.buckets[id].head.next = victim;
  
  release(&bcache.buckets[id].lock);
  acquiresleep(&victim->lock);
  return victim;
}

// Return a locked buf with the contents of the indicated block.
struct buf*
bread(uint dev, uint blockno)
{
  struct buf *b;

  b = bget(dev, blockno);
  if(!b->valid) {
    virtio_disk_rw(b, 0);
    b->valid = 1;
  }
  return b;
}

// Write b's contents to disk.  Must be locked.
void
bwrite(struct buf *b)
{
  if(!holdingsleep(&b->lock))
    panic("bwrite");
  virtio_disk_rw(b, 1);
}

// Release a locked buffer.
// Move to the head of the most-recently-used list.
void
brelse(struct buf *b)
{
  if(!holdingsleep(&b->lock))
    panic("brelse");

  releasesleep(&b->lock);

  int id = b->blockno % NBUCKET;
  acquire(&bcache.buckets[id].lock);

  b->refcnt--;
  if (b->refcnt == 0) {
    b->timestamp = ticks;
  }
  
  release(&bcache.buckets[id].lock);
}

void
bpin(struct buf *b) {
  int id = b->blockno % NBUCKET;
  acquire(&bcache.buckets[id].lock);
  b->refcnt++;
  release(&bcache.buckets[id].lock);
}

void
bunpin(struct buf *b) {
  int id = b->blockno % NBUCKET;
  acquire(&bcache.buckets[id].lock);
  b->refcnt--;
  release(&bcache.buckets[id].lock);
}



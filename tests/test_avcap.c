/* SPDX-License-Identifier: GPL-3.0-or-later
 * Adapted from ps5-web-stream, Copyright (C) 2026 heydemoura */
/* Host regression for native API sequencing, cleanup and packet metadata. */
#include <assert.h>
#include "../src/avcap.c"
#include "../src/layout.c"
uint32_t kernel_get_fw_version(void) { return 0; }
static const capture_layout *L;
static int initialized, terminated, starts, stops, closes, running, registered;
static int open_error, start_error, header_error, read_result = 5, executable = 1;
static int key_requests, key_error, next_idr = 1, release_error;
static unsigned registrations[2], releases[2];
static uint32_t expected_resolution = 4, expected_bitrate = 8000000, expected_fps = 60;
static int resource = 0xb4;
static int expected_resource(void) { return resource; }
static uint64_t next_pts = UINT64_C(240000)*20000000+4004;
static uint64_t now_tsc = UINT64_C(240000)*20000000+4004;
static uint64_t read_tsc(void) { return now_tsc; }
static void (*callback)(int,int,void *);
static uint32_t get32(const void *p, size_t off) {
  uint32_t v; memcpy(&v,(const uint8_t *)p+off,4); return v;
}
static int init(void) { ++initialized; return 0; }
static int term(void) { ++terminated; return 0; }
static int mode(int *out) { assert(initialized); *out=0x13c; return 0; }
static int ra_set(int id, void (*fn)(int,int,void *), void *arg) {
  assert((id==0xb4 || id==12) && !arg);
  unsigned slot = id==12;
  assert(!(registered & (1<<slot)));
  registered |= 1<<slot; registrations[slot]++; callback=fn; return 0;
}
static int ra_check(int id,const char *state) {
  assert(!strcmp(state,"RUNNING")); return id==expected_resource() ? executable : 0;
}
static int ra_state(int id,const char *state,void *arg,int pid) {
  assert(id==expected_resource() && !arg && pid==getpid());
  if (!strcmp(state,"STOP") && release_error) return release_error;
  running=!strcmp(state,"RUNNING");
  if (!running) releases[id==12]++;
  /* A delayed callback for the other registered resource must not complete
   * or fail the current negotiation. */
  uint8_t info[0x18+0x20] = {0};
  uint32_t count=1; memcpy(info+4,&count,sizeof(count));
  strcpy((char *)info+0x18,state);
  callback(id==0xb4 ? 12 : 0xb4,1,info);
  assert(atomic_load(&g_ra_event)==0);
  strcpy((char *)info+0x18,running ? "STOP" : "RUNNING"); info[0]=1;
  callback(id,1,info); assert(atomic_load(&g_ra_event)==0);
  strcpy((char *)info+0x18,state);
  callback(id,1,info); return 0;
}
static int ra_clear(int id) {
  assert(id==0xb4 || id==12); registered &= ~(1<<(id==12)); return 0;
}
static int rejects, attempts;
static int open_video(void **handle,void *p,int flag) {
  assert(!flag && running);
  int first = !attempts++;
  int proven = L->request_size==0x2e0 && first; /* ps5-web-stream's request, byte for byte */
  assert(get32(p,0)==L->request_size && get32(p,8)==0x28);
  assert(get32(p,0x14)==2 && get32(p,0x18)==expected_resolution && get32(p,0x1c)==1);
  assert(get32(p,0x24)==0 && get32(p,0x28)==(uint32_t)expected_resource() && get32(p,L->mode)==0x13c);
  assert(get32(p,L->rate)==L->rate_size && get32(p,L->rate+8u)==0x20);
  assert(get32(p,L->rate+0x14u)==expected_bitrate);
  assert(get32(p,L->rate+0x18u)==(uint64_t)expected_bitrate*1001/(expected_fps*1000));
  assert(get32(p,L->image)==L->image_size && get32(p,L->image+8u)==L->image_item);
  if (proven) {
    uint32_t frame_bits=(uint32_t)((uint64_t)expected_bitrate*1001/60000);
    assert(get32(p,0x40)==1 && get32(p,0x44)==68 && get32(p,0x48)==1 && get32(p,0x4c)==11200);
    assert(get32(p,0x10c)==frame_bits/8 && get32(p,0x198)==0x50 && !get32(p,0x1a0));
    assert(!get32(p,0x208) && !get32(p,0x20c) && get32(p,0x2b4)==0x101 && get32(p,0x2c4)==110);
    assert(get32(p,0x58)==1 && get32(p,0x5c)==9 && get32(p,0x2a4)==2);
    if (rejects) { rejects--; return AVCAP_INVALID; }
    if (open_error) return open_error;
    *handle=(void *)(uintptr_t)1; return 0;
  }
  assert(get32(p,L->width)==(expected_resolution==4 ? 1920u : 1280u));
  assert(get32(p,L->width+4u)==(expected_resolution==4 ? 1080u : 720u));
  assert(get32(p,L->paste)==0x88 && get32(p,L->paste+8u)==UINT32_MAX && get32(p,L->color)==2);
  unsigned group=L->rate+L->rate_size;
  assert(get32(p,group)==(L->request_size!=0x2e0 && !first ? 0x50u : 0u)); /* second try names the group's size */
  for (unsigned i=group+4; i<L->image; i++) assert(!((uint8_t *)p)[i]);
  if (L->init) assert(get32(p,0x58)==1 && get32(p,0x5c)==9);
  if (rejects) { rejects--; return AVCAP_INVALID; }
  if (open_error) return open_error;
  *handle=(void *)(uintptr_t)1; return 0;
}
static int try_open(const avcap_config *c,const capture_layout *l) { attempts=0; return avcap_open(c,l); }
static int headers(void *h,void *out) {
  assert(h && get32(out,0)==0x1a8);
  if (header_error) return header_error;
  uint8_t *p=out; uint64_t n=1; memcpy(p+0x10,&n,8);p[0x18]=0x67;
  memcpy(p+0x98,&n,8);p[0xa0]=0x68; return 0;
}
static int start(void *h) { assert(h); ++starts; return start_error; }
static int stop(void *h) { assert(h); ++stops; return 0; }
static int close_video(void *h) { assert(h); ++closes; return 0; }
static int request_key(void *h) { assert(h); ++key_requests; return key_error; }
static int read_video(void *h,void *out,uint64_t cap,void *info,int flags) {
  assert(h && flags==1 && cap>=5);
  if (read_result<=0) return read_result;
  memcpy(out,"\0\0\0\1\x65",5);
  ((uint8_t *)out)[4] = next_idr ? 0x65 : 0x41;
  uint64_t pts=next_pts;
  uint64_t dts=pts-4004;
  memcpy((uint8_t *)info+8,&pts,8);memcpy((uint8_t *)info+16,&dts,8);
  return read_result;
}
int main(void) {
  g_lib=g_ra_lib=(void *)(uintptr_t)1;
  p_Initialize=init;p_Terminate=term;p_GetVideoOutMode=mode;p_OpenVideo=open_video;
  p_GetHeaders=headers;p_Start=start;p_Stop=stop;p_Close=close_video;p_ReadVideo=read_video;
  p_RequestKeyFrame=request_key;
  p_ReadTsc=read_tsc; g_tsc_frequency=240000;
  p_RaSet=ra_set;p_RaCheck=ra_check;p_RaState=ra_state;p_RaClear=ra_clear;
  avcap_config cfg={1920,1080,60,8000};
  L=layout_for(0x11600005);
  assert(avcap_resource_id()==-1);
  assert(try_open(&cfg,L)==AVCAP_INVALID);
  assert(avcap_init()==0 && avcap_init()==0 && initialized==1);
  assert(try_open(&cfg,L)==0);
  assert(avcap_resource_id()==0xb4);
  assert(try_open(&cfg,L)==AVCAP_INVALID); /* active handle cannot be overwritten */
  uint8_t buf[512];avcap_frame frame;
  read_result=AVCAP_EMPTY;assert(avcap_read_video(buf,sizeof(buf),&frame)==0);
  read_result=AVCAP_OVERRUN;assert(avcap_read_video(buf,sizeof(buf),&frame)==0);
  read_result=AVCAP_INVALID;assert(avcap_read_video(buf,sizeof(buf),&frame)==AVCAP_INVALID);
  read_result=5;assert(avcap_read_video(buf,sizeof(buf),&frame)==1);
  assert(frame.keyframe && frame.len==15);
  assert(buf[4]==0x67 && buf[9]==0x68 && buf[14]==0x65);
  assert(frame.pts_us==UINT64_C(20000000016683) && frame.dts_us==UINT64_C(20000000000000));
  assert(avcap_read_video(buf,5,&frame)==AVCAP_INVALID); /* no header-buffer overflow */
  next_idr=0; next_pts+=479999; /* Just before two seconds: no request. */
  assert(avcap_read_video(buf,sizeof(buf),&frame)==1 && !frame.keyframe && frame.len==5);
  assert(key_requests==0);
  ++next_pts;
  assert(avcap_read_video(buf,sizeof(buf),&frame)==1 && key_requests==1);
  assert(avcap_read_video(buf,sizeof(buf),&frame)==1 && key_requests==1);
  next_idr=1;next_pts+=4004;
  assert(avcap_read_video(buf,sizeof(buf),&frame)==1 && frame.keyframe && frame.len==15);
  assert(key_requests==1); /* Arrival resets the next request deadline. */
  next_idr=0;next_pts+=480000;key_error=(int)0x81950008;
  assert(avcap_read_video(buf,sizeof(buf),&frame)==key_error);
  assert(key_requests==2 && avcap_last_error()==key_error);key_error=0;
  avcap_close();assert(!g_video && !running && registered && stops==1 && closes==1);
  assert(!terminated && g_initialized); /* audio still owns shared service */
  open_error=(int)0x81950008;assert(try_open(&cfg,L)==open_error);
  assert(!running && registered && closes==1);open_error=0;
  header_error=(int)0x81950001;assert(try_open(&cfg,L)==header_error);
  assert(!running && registered && closes==2);header_error=0;
  start_error=(int)0x80c78000;assert(try_open(&cfg,L)==start_error);
  assert(!running && registered && closes==3);start_error=0;
  executable=2;running=1;
  unsigned prior_releases=releases[0];
  assert(try_open(&cfg,L)==(int)0x81950008);
  avcap_close(); assert(running && releases[0]==prior_releases);
  executable=1;running=0;assert(try_open(&cfg,L)==0);
  now_tsc += UINT64_C(240000)*60;
  next_pts+=480000;
  assert(avcap_read_video(buf,sizeof(buf),&frame)==1 && key_requests==2);
  assert(frame.pts_us == (now_tsc/240000)*1000000 + (now_tsc%240000)*1000000/240000);
  uint64_t first = frame.pts_us;
  now_tsc += 12345; next_pts += 4004;
  assert(avcap_read_video(buf,sizeof(buf),&frame)==1);
  assert(frame.pts_us-first == 16683); /* delivery jitter never replaces source cadence */
  /* Reopening resets the request clock even if capture time advanced. */
  avcap_close();
  assert(!running && registered);
  assert(try_open(&cfg,L)==0);
  release_error=(int)0x819b0001;
  avcap_close(); assert(g_ra_owned && running);
  assert(try_open(&cfg,L)==(int)0x81950008); /* no new allocation before release */
  release_error=0; avcap_close(); assert(!g_ra_owned && !running);
  static const uint32_t versions[] = {0x03200004,0x04510001,0x05500008,0x06020004,0x09400008,
    0x10010000,0x11000043,0x12020000,0x13200006,0x14230000};
  static const avcap_config modes[] = {{1280,720,60,5000}, {1920,1080,60,6000}};
  for (unsigned v=0; v<sizeof(versions)/sizeof(versions[0]); v++)
    for (unsigned i=0; i<2; i++) {
      L=layout_for(versions[v]); assert(L);
      expected_resolution=3+i; expected_bitrate=(uint32_t)modes[i].bitrate*1000;
      assert(try_open(&modes[i],L)==0);
      avcap_close(); assert(!running && registered);
      /* Rejected as invalid: the other known request is tried, once. */
      rejects=1; assert(try_open(&modes[i],L)==0 && attempts==2);
      avcap_close(); assert(!running);
      rejects=2; assert(try_open(&modes[i],L)==AVCAP_INVALID && attempts==2 && !running);
      open_error=(int)0x81950008; assert(try_open(&modes[i],L)==open_error && attempts==1); open_error=0;
    }
  assert(registrations[0]==1 && registrations[1]==1); /* the refused open above tried both */
  /* Consoles that only know the other resource ID still work. */
  resource=12;
  assert(try_open(&modes[1],L)==0 && avcap_resource_id()==12);
  avcap_close(); assert(!running && releases[1]==1);
  assert(try_open(&modes[1],NULL)==AVCAP_INVALID);
  avcap_terminate();avcap_terminate();assert(terminated==1 && !registered);
  puts("avcap: ok");
  return 0;
}

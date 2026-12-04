/* Checks of the design system's fixed-point code on the host: easings against a reference, springs settle, an interrupted spring keeps its velocity.
 *   gcc -Wall -O1 -Ikernel/display -o /tmp/ds_selftest tools/ds_selftest.c kernel/display/ds.c -lm && /tmp/ds_selftest */
#include <stdio.h>
#include <math.h>
#include "ds.h"
int main(void){
  int bad=0;
  /* bezier: monotonic, endpoints, ease-out is above linear at 25% */
  for (int e=0;e<DS_EASES;e++){ ds_bezier_t b=ds_easing(e); int prev=-1;
    for(int x=0;x<=DS_Q;x+=655){ int y=ds_bezier_at(b,x); if(y<prev-8){bad++;printf("not monotonic e%d x%d\n",e,x);} prev=y; }
    printf("ease %d: y(0.25)=%.3f y(0.5)=%.3f y(1)=%.3f\n",e,ds_bezier_at(b,DS_Q/4)/65536.0,ds_bezier_at(b,DS_Q/2)/65536.0,ds_bezier_at(b,DS_Q)/65536.0); }
  /* reference: CSS ease-out (0.23,1,0.32,1) at x=.25 solved in double */
  { double x1=.23,y1=1,x2=.32,y2=1,t=.5,lo=0,hi=1; for(int i=0;i<60;i++){t=(lo+hi)/2; double u=1-t; double x=3*u*u*t*x1+3*u*t*t*x2+t*t*t; if(x<.25)lo=t;else hi=t;} double u=1-t; printf("ref y(0.25)=%.3f\n",3*u*u*t*y1+3*u*t*t*y2+t*t*t); }
  /* springs: settle time, overshoot, interrupt keeps velocity */
  for (int s=0;s<DS_SPRINGS;s++){ ds_spring_cfg_t c=ds_spring_preset(s); ds_anim_t a; ds_anim_set(&a,0); ds_anim_to(&a,DS_Q);
    int t=0,peak=0; while(!ds_anim_done(&a)&&t<5000){ ds_anim_step(&a,c,1); t++; if(a.x>peak)peak=a.x; }
    printf("spring %d (k%d c%d): settles %d ms, overshoot %.1f%%\n",s,c.stiffness,c.damping,t,(peak-DS_Q)*100.0/DS_Q);
    if(t>=5000)bad++; }
  { ds_spring_cfg_t c=ds_spring_preset(DS_SPRING_SMOOTH); ds_anim_t a; ds_anim_set(&a,0); ds_anim_to(&a,DS_Q); ds_anim_step(&a,c,80); int v=a.v,x=a.x; ds_anim_to(&a,0); printf("interrupt: x=%d v=%d kept x=%d v=%d\n",x,v,a.x,a.v); if(a.v!=v||a.x!=x)bad++; }
  /* concentric, hit pad, durations */
  printf("concentric(16,6)=%d (16,20)=%d  hit pad touch h28=%d\n",ds_concentric(16,6),ds_concentric(16,20),(ds_prefs.touch=1,ds_hit_pad(28)));
  printf("dur base in %d out %d\n",ds_duration(DS_DUR_BASE,0),ds_duration(DS_DUR_BASE,1));
  printf("accent light %06X, label dark alpha %d\n",ds_color(DS_C_ACCENT),(ds_prefs.mode=DS_DARK,ds_color_alpha(DS_C_LABEL2)));
  printf("bad=%d\n",bad); return bad;}

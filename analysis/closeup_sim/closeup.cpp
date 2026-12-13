// Build: as ctreplay (the constellation library, pssense LED model); run with <light shift mm> <views per distance>.
// WANT = lights visible, PRIOR_ROT = predicted rotation's error (rad per axis). Prints right/wrong % per distance.
// Lost controller near the headset: the driver's real search on simulated views. argv: shift_mm n
#include "correspondence_search.h"
#include "led_search_model.h"
#include "camera_model.h"
#include "math/m_api.h"
#include "math/m_vec3.h"
#include "pssense/pssense_led_model.h"
#include <random>
#include <vector>
#include <cstdio>
#include <algorithm>
#include <cmath>
int main(int c,char**v){double pr=getenv("PRIOR_ROT")?atof(getenv("PRIOR_ROT")):.05;
 double shift=atof(v[1]);int N=atoi(v[2]);enum u_logging_level lvl=U_LOGGING_ERROR;
 std::vector<t_constellation_tracker_led> L(pssense_right_leds,pssense_right_leds+ARRAY_SIZE(pssense_right_leds));
 for(size_t i=0;i<L.size();i++){math_vec3_accum(&pssense_led_emission_offsets[i],&L[i].position);}
 t_constellation_tracker_led_model m={};m.leds=L.data();m.led_count=L.size();m.match_parameters=DEFAULT_MATCH_PARAMETERS;
 auto*sm=t_constellation_search_model_new(0,&m);
 camera_model cam={};cam.width_true=cam.height_true=1016;cam.calib_pinhole.fx=cam.calib_pinhole.fy=381;cam.calib_pinhole.cx=cam.calib_pinhole.cy=508;cam.calib_pinhole.model=T_DISTORTION_PINHOLE;cam.calib_true=cam.calib_pinhole;cam.left_pinhole=cam.top_pinhole=-1700;cam.right_pinhole=cam.bottom_pinhole=2700;
 auto*cs=correspondence_search_new(&lvl,&cam);
 double E[]={.10,.15,.20,.30,.50,.80};int nd=5;
 for(int b=0;b<nd;b++){
  int right=0,wrong=0,none=0,tot=0;std::mt19937 g(100+b);std::normal_distribution<double>n01;std::uniform_real_distribution<double>u(0,1);
  while(tot<N){
   xrt_quat q={(float)n01(g),(float)n01(g),(float)n01(g),(float)n01(g)};math_quat_normalize(&q);
   double d=E[b]+(E[b+1]-E[b])*u(g),off=(20+50*u(g))*M_PI/180,ph=2*M_PI*u(g);
   xrt_pose T={q,{(float)(d*sin(off)*cos(ph)),(float)(d*sin(off)*sin(ph)),(float)(d*cos(off))}};
   std::vector<std::pair<double,t_blob>>B;double ax=2*M_PI*u(g);
   for(auto&l:L){xrt_vec3 P,nr;math_pose_transform_point(&T,&l.position,&P);math_quat_rotate_vec3(&T.orientation,&l.normal,&nr);if(P.z<.02)continue;xrt_vec3 w=P;math_vec3_normalize(&w);if(m_vec3_dot(w,nr)>-.15)continue;
    double k=shift*1e-3/sqrt(2.);xrt_vec3 Q={P.x+(float)(k*n01(g)),P.y+(float)(k*n01(g)),P.z+(float)(k*n01(g))};
    double x=Q.x/Q.z,y=Q.y/Q.z,r=hypot(x,y),th=atan(r)+.12/381*n01(g),a=atan2(y,x)+.12/381*n01(g)/std::max(.2,sin(atan(r)));if(th>76*M_PI/180)continue;r=tan(th);
    t_blob o={};o.blob_id=B.size()+1;o.matched_device_id=XRT_CONSTELLATION_INVALID_DEVICE_ID;o.matched_device_led_id=XRT_CONSTELLATION_INVALID_LED_ID;o.center_undistorted={(float)(508+381*r*cos(a)),(float)(508+381*r*sin(a))};o.center_distorted={(float)(508+381*th*cos(a)),(float)(508+381*th*sin(a))};float sz=std::max(2.,381*.005/m_vec3_len(P));o.size={sz,sz};o.brightness=.5;
    double s=(P.x-T.position.x)*cos(ax)+(P.y-T.position.y)*sin(ax);B.push_back({s,o});}
   int want=5+(int)(4*u(g));if(getenv("WANT"))want=atoi(getenv("WANT"));if((int)B.size()<want)continue;
   // what a hand or the view's edge leaves: the lights on one side
   std::sort(B.begin(),B.end(),[](auto&a,auto&b){return a.first<b.first;});B.resize(want);
   std::vector<t_blob>bl;for(auto&p:B)bl.push_back(p.second);
   int ex=(int)(3*u(g));for(int i=0;i<ex;i++){t_blob o=bl[0];o.blob_id=90+i;double th=70*u(g)*M_PI/180,a=2*M_PI*u(g);o.center_undistorted={(float)(508+381*tan(th)*cos(a)),(float)(508+381*tan(th)*sin(a))};o.size={4,4};bl.push_back(o);}
   for(auto&o:bl)o.center_homogenized={(o.center_undistorted.x-508)/381,(o.center_undistorted.y-508)/381,1};std::shuffle(bl.begin(),bl.end(),g);tot++;
   xrt_pose p=T;xrt_vec3 e={(float)(.06*n01(g)),(float)(.06*n01(g)),(float)(.06*n01(g))};math_vec3_accum(&e,&p.position);
   xrt_vec3 rv={(float)(pr*n01(g)),(float)(pr*n01(g)),(float)(pr*n01(g))};xrt_quat dq={rv.x/2,rv.y/2,rv.z/2,1};math_quat_normalize(&dq);math_quat_rotate(&p.orientation,&dq,&p.orientation);
   xrt_vec3 pe={.05f,.05f,.05f},re={.2f,.2f,.2f},grav={0,1,0},upc={0,-1,0},upd;xrt_quat inv;math_quat_invert(&T.orientation,&inv);math_quat_rotate_vec3(&inv,&upc,&upd);
   pose_metrics sc;correspondence_search_set_blobs(cs,bl.data(),bl.size());
   bool ok=correspondence_search_find_one_pose(cs,sm,(correspondence_search_flags)(CS_FLAG_SHALLOW_SEARCH|CS_FLAG_DEEP_SEARCH|CS_FLAG_HAVE_POSE_PRIOR|CS_FLAG_STOP_FOR_STRONG_MATCH),&p,&pe,&re,&grav,.6f,&upd,&upc,(float)(35*M_PI/180),&sc);
   if(!ok){none++;continue;}xrt_quat df;math_quat_unrotate(&p.orientation,&T.orientation,&df);double an=2*acos(std::min(1.f,fabsf(df.w)))*180/M_PI;
   (m_vec3_len(m_vec3_sub(p.position,T.position))<.05&&an<15?right:wrong)++;}
  printf(" %5.1f/%4.1f",100.*right/tot,100.*wrong/tot);}
 puts("");}

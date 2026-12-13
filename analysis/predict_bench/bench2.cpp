// Simulated camera loss: every method starts from the fusion's own last solve and gets only IMU samples after it.
#include <Eigen/Dense>
#include <Eigen/Geometry>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <vector>
#include <string>
#include <map>
#include <functional>
#include <algorithm>
#include <chrono>
using namespace Eigen; using V3=Vector3d; using Q=Quaterniond; using std::vector;
static const double G=9.81; static const V3 g(0,-G,0);
struct S{double t;V3 p,v,ba,bg,sa;Q q,mi;}; struct I{double t;V3 g,a;};
static V3 fl(V3 x){return V3(x.x(),-x.y(),-x.z());} static Q fq(Q q){return Q(q.w(),q.x(),-q.y(),-q.z());} // CV<->XR axes
static Q ex(V3 w){double a=w.norm(); if(a<1e-12)return Q::Identity(); return Q(AngleAxisd(a,w/a));}
static int64_t T0=0;
vector<S> loadS(const char*f,int dev){vector<S> o; FILE*h=fopen(f,"r"); char l[1024]; while(fgets(l,1024,h)){int d;long long t;double x[24]; char*c=l; d=strtol(c,&c,10); t=strtoll(c+1,&c,10); for(int i=0;i<23;i++)x[i]=strtod(c+1,&c); if(d!=dev)continue;
 S s; s.t=(t-T0)/1e9; s.p=fl(V3(x[0],x[1],x[2])); s.q=fq(Q(x[6],x[3],x[4],x[5])).normalized(); s.v=fl(V3(x[7],x[8],x[9])); s.ba=fl(V3(x[10],x[11],x[12])); s.bg=fl(V3(x[13],x[14],x[15])); s.sa=V3(x[16],x[17],x[18]); s.mi=fq(Q(x[22],x[19],x[20],x[21])).normalized();
 while(!o.empty()&&o.back().t>=s.t-1e-9)o.pop_back(); o.push_back(s);} fclose(h); return o;}
vector<I> loadI(const char*f){vector<I> o; FILE*h=fopen(f,"r"); char l[1024]; while(fgets(l,1024,h)){if(l[0]=='#')continue; long long t,u;double x[6]; if(sscanf(l,"%lld,%lld,%lf,%lf,%lf,%lf,%lf,%lf",&t,&u,x,x+1,x+2,x+3,x+4,x+5)!=8)continue; o.push_back({(t-T0)/1e9,V3(x[0],x[1],x[2]),V3(x[3],x[4],x[5])});} fclose(h); return o;}
struct Case{int ds,i0; S s; const I*im; int n; const vector<S>*hist; };
static const vector<double> HZ={.05,.1,.25,.5,1,2};
// opts for IMU propagation
struct Imu{bool mid=true; int calib=0; /*0 fusion, 1 scale=1, 2 scale 1+bias 0, 3 scale clamp .95-1.05*/ };
struct St{double t;V3 p,v;Q q;V3 w,a;};
static inline void prop(St&x,const I&m,const I*prev,const S&s,const Imu&o){double dt=std::max(0.,m.t-x.t); V3 sc=s.sa,ba=s.ba; if(o.calib==1)sc=V3::Ones(); if(o.calib==2){sc=V3::Ones();ba.setZero();} if(o.calib==3)sc=sc.cwiseMax(.95).cwiseMin(1.05);
 V3 a=s.mi*(m.a-ba).cwiseProduct(sc), w=s.mi*(m.g-s.bg); // IMU to model frame
 if(o.mid){ V3 a0=prev?V3(s.mi*(prev->a-ba).cwiseProduct(sc)):a, w0=prev?V3(s.mi*(prev->g-s.bg)):w; w=.5*(w+w0); Q q1=(x.q*ex(w*dt)).normalized(); V3 aw=.5*(x.q*a0+q1*a)+g; x.p+=x.v*dt+.5*aw*dt*dt; x.v+=aw*dt; x.q=q1; x.a=aw; }
 else { V3 aw=x.q*a+g; x.p+=x.v*dt+.5*aw*dt*dt; x.v+=aw*dt; x.q=(x.q*ex(w*dt)).normalized(); x.a=aw; } x.w=x.q*w; x.t=m.t; }
using Out=vector<V3>; using F=std::function<void(const Case&,Out&,vector<Q>*)>;
// run the IMU over the horizon grid, calling emit at each horizon
template<class Fn> void run(const Case&c,const Imu&o,Fn step){ St x{c.s.t,c.s.p,c.s.v,c.s.q,V3::Zero(),V3::Zero()}; size_t h=0; for(int k=0;k<c.n&&h<HZ.size();k++){ while(h<HZ.size()&&c.im[k].t>c.s.t+HZ[h]){ St y=x; double d=c.s.t+HZ[h]-x.t; y.p+=y.v*d; step(y,(int)h,0.); h++; } if(h>=HZ.size())break; double dt=c.im[k].t-x.t; prop(x,c.im[k],k?&c.im[k-1]:(c.im-1),c.s,o); step(x,-1,dt);} for(;h<HZ.size();h++){St y=x; step(y,(int)h,0.);} }
F hold(){return [](const Case&c,Out&o,vector<Q>*){for(auto&x:o)x=c.s.p;};}
F cvel(double tau){return [=](const Case&c,Out&o,vector<Q>*){for(size_t h=0;h<o.size();h++)o[h]=c.s.p+c.s.v*(tau>0?tau*(1-exp(-HZ[h]/tau)):HZ[h]);};}
F imu(Imu im){return [=](const Case&c,Out&o,vector<Q>*r){run(c,im,[&](St&x,int h,double){if(h>=0){o[h]=x.p; if(r)(*r)[h]=x.q;}});};}
// driver: IMU until cut, then coast tau and swing L about -Z
F drv(double cut,double tau,double L,Imu im){return [=](const Case&c,Out&o,vector<Q>*){bool held=false;V3 b,v;Q q0;double t0=0; run(c,im,[&](St&x,int h,double){double t=x.t-c.s.t; if(h>=0)t=HZ[h]; if(t<=cut+1e-9){if(h>=0)o[h]=x.p; return;} if(!held){held=true;b=x.p;v=x.v;q0=x.q;t0=t;} if(h>=0){double u=t-t0; o[h]=b+v*(tau>0?tau*(1-exp(-u/tau)):0)+L*(x.q*V3(0,0,-1)-q0*V3(0,0,-1));}});};}
// F: ESKF mean with its (analytic) uncertainty, blended with the hand model by inverse variance
struct B{double sv,sa,s0,smax,T,tau,L;bool scale,rest;Imu im;};
struct Rest{double t0=-1;V3 gm=V3::Zero(),am=V3::Zero();double n=0,g2=0,a2=0; bool still=false; void add(const I&m,double win){ if(t0<0)t0=m.t; n++; V3 dg=m.g-gm; gm+=dg/n; g2+=dg.dot(m.g-gm); V3 da=m.a-am; am+=da/n; a2+=da.dot(m.a-am); if(m.t-t0>=win){ still=n>10&&sqrt(g2/n)<.05&&sqrt(a2/n)<.25&&gm.norm()<.08&&fabs(am.norm()-G)<.5; t0=-1;gm.setZero();am.setZero();n=g2=a2=0;} } };
F blend(B b){return [=](const Case&c,Out&o,vector<Q>*){ V3 ez(0,0,-1); V3 arm=c.s.q*ez; Rest r; double act=c.s.v.norm(); double vmax=act; V3 off=V3::Zero(); int k=0; V3 frozen=V3::Zero(); bool fz=false;
 auto est=[&](const St&x,double t){ V3 pr=c.s.p+c.s.v*b.tau*(1-exp(-t/b.tau))+b.L*(x.q*ez-arm); double sc=b.scale?std::min(1.,(act*.5+.05)/.6):1; double sp2=b.s0*b.s0+pow(b.smax*sc*(1-exp(-t/b.T)),2), si2=pow(b.sv*t,2)+pow(.5*b.sa*t*t,2); double w=sp2/(sp2+si2); return V3(pr+w*(x.p-pr)); };
 run(c,b.im,[&](St&x,int h,double){ double t=h>=0?HZ[h]:x.t-c.s.t; if(h<0){ if(b.rest){ r.add(c.im[k],.1); if(r.still&&!fz){fz=true;frozen=est(x,t);} if(!r.still&&fz){ // moves again: go on from where it stood
    fz=false; off=V3::Zero(); } } act+=(0.)*vmax; k++; return;} o[h]=fz?frozen:est(x,t); }); };}
// E: regulator (Meta/PX4 style): recursive KF with anchor and rotation-inferred velocity pseudo-measurements, per axis
struct R_{double sa,sv0,pmin,pmax,Tr,svel,L,rate;bool rest;Imu im;};
F reg(R_ b){return [=](const Case&c,Out&o,vector<Q>*){ V3 ez(0,0,-1); V3 arm0=c.s.q*ez; V3 anchor=c.s.p; Matrix2d P; P<<1e-6,0,0,b.sv0*b.sv0; V3 dp=V3::Zero(),dv=V3::Zero(); double lastm=0,tm=0; Rest r; int k=0; St last; // dp,dv: corrections to the free IMU mean
 run(c,b.im,[&](St&x,int h,double dt){ if(h>=0){o[h]=x.p+dp; return;} dp+=dv*dt; Matrix2d Fm; Fm<<1,dt,0,1; P=Fm*P*Fm.transpose(); double q=b.sa*b.sa*dt*.05; P(0,0)+=q*dt*dt/3;P(0,1)+=q*dt/2;P(1,0)+=q*dt/2;P(1,1)+=q; double t=x.t-c.s.t; if(b.rest){r.add(c.im[k],.1);} k++;
  if(t-lastm<1/b.rate)return; double el=t-lastm; lastm=t; bool st=b.rest&&r.still; if(!st)tm+=el; V3 pe=x.p+dp, ve=x.v+dv; if(st){anchor=pe-b.L*(x.q*ez-arm0);} V3 zp=anchor+b.L*(x.q*ez-arm0), zv=st?V3(0,0,0):V3(x.w.cross(b.L*(x.q*ez))); double sp=st?b.pmin:std::min(b.pmax,b.pmin*exp(tm/b.Tr)), sv=st?.02:b.svel;
  // position then velocity update
  {double s=P(0,0)+sp*sp; Vector2d K(P(0,0)/s,P(1,0)/s); V3 i=zp-pe; dp+=K(0)*i; dv+=K(1)*i; Matrix2d A; A<<1-K(0),0,-K(1),1; P=A*P;}
  {double s=P(1,1)+sv*sv; Vector2d K(P(0,1)/s,P(1,1)/s); V3 i=zv-(x.v+dv); dp+=K(0)*i; dv+=K(1)*i; Matrix2d A; A<<1,-K(0),0,1-K(1); P=A*P;} }); };}
// camera-history methods (no IMU): last fixes of the fusion
static vector<std::pair<double,V3>> past(const Case&c,double win){vector<std::pair<double,V3>> o; for(int i=c.i0;i>=0&&(*c.hist)[i].t>c.s.t-win;i--)o.push_back({(*c.hist)[i].t-c.s.t,(*c.hist)[i].p}); std::reverse(o.begin(),o.end()); return o;}
F desp(double al){return [=](const Case&c,Out&o,vector<Q>*){auto h=past(c,.7); V3 s1=h[0].second,s2=s1; for(auto&x:h){s1=al*x.second+(1-al)*s1; s2=al*s1+(1-al)*s2;} for(size_t k=0;k<o.size();k++){double tau=HZ[k]*60; o[k]=(2+al*tau/(1-al))*s1-(1+al*tau/(1-al))*s2;}};}
F abg(double al,double be,double ga,double tv){return [=](const Case&c,Out&o,vector<Q>*){auto h=past(c,.7); V3 p=h[0].second,v=V3::Zero(),a=V3::Zero(); for(size_t i=1;i<h.size();i++){double T=h[i].first-h[i-1].first; V3 pp=p+v*T+.5*a*T*T,vp=v+a*T,r=h[i].second-pp; p=pp+al*r; v=vp+be/T*r; a=a+ga/(2*T*T)*r;} for(size_t k=0;k<o.size();k++){double t=HZ[k],e=tv>0?tv*(1-exp(-t/tv)):t; o[k]=p+v*e+.5*a*e*e;}};}
// IMM: still / constant velocity / constant acceleration on camera positions, 3 axes sharing the model weights
F imm(double q0,double q1,double q2,double stay){return [=](const Case&c,Out&o,vector<Q>*){ auto h=past(c,.7); const int M=3; Matrix3d Pm[M]; Matrix<double,3,3> X[M]; V3 mu(1/3.,1/3.,1/3.); Matrix3d tr=Matrix3d::Constant((1-stay)/2); tr.diagonal().setConstant(stay); for(int m=0;m<M;m++){X[m].setZero();X[m].row(0)=h[0].second.transpose();Pm[m]=V3(1e-4,m?1:1e-9,m==2?25:1e-9).asDiagonal();} const double rr=4e-6;
 auto pred=[&](int m,double T,Matrix3d&A,Matrix3d&Qm){A.setIdentity();Qm.setZero(); if(m==0){A(1,1)=A(2,2)=0;Qm(0,0)=q0*T;} if(m==1){A(0,1)=T;A(2,2)=0; Qm(0,0)=q1*T*T*T/3;Qm(0,1)=Qm(1,0)=q1*T*T/2;Qm(1,1)=q1*T;} if(m==2){A(0,1)=T;A(0,2)=.5*T*T;A(1,2)=T; double t2=T*T,t3=t2*T; Qm<<t3*t2/20,t2*t2/8,t3/6,t2*t2/8,t3/3,t2/2,t3/6,t2/2,T; Qm*=q2;}};
 for(size_t i=1;i<h.size();i++){ double T=h[i].first-h[i-1].first; V3 cj=tr.transpose()*mu; Matrix3d Pn[M]; Matrix3d Xn[M]; for(int j=0;j<M;j++){Xn[j].setZero();Pn[j].setZero(); for(int a=0;a<M;a++)Xn[j]+=tr(a,j)*mu(a)/cj(j)*X[a]; for(int a=0;a<M;a++){Matrix3d d=X[a]-Xn[j]; Pn[j]+=tr(a,j)*mu(a)/cj(j)*(Pm[a]+d*d.transpose()/3);}} V3 L; for(int m=0;m<M;m++){Matrix3d A,Qm;pred(m,T,A,Qm); X[m]=A*Xn[m]; Pm[m]=A*Pn[m]*A.transpose()+Qm; double s=Pm[m](0,0)+rr; RowVector3d in=h[i].second.transpose()-X[m].row(0); V3 K=Pm[m].col(0)/s; X[m]+=K*in; Pm[m]-=K*Pm[m].row(0); L(m)=-.5*in.squaredNorm()/s-1.5*log(s);} L.array()-=L.maxCoeff(); for(int m=0;m<M;m++)mu(m)=std::max(1e-6,cj(m)*exp(L(m))); mu/=mu.sum(); }
 // no more measurements: only the transitions change the weights
 V3 w=mu; double t=0; size_t k=0; while(k<o.size()){ t+=1/60.; w=tr.transpose()*w; while(k<o.size()&&HZ[k]<=t+1e-9){ V3 r=V3::Zero(); for(int m=0;m<M;m++){Matrix3d A,Qm;pred(m,HZ[k],A,Qm); r+=w(m)*(A*X[m]).row(0).transpose();} o[k]=r; k++; } }};}
F gp(double win,double ls,double sf,double sn){return [=](const Case&c,Out&o,vector<Q>*){auto h=past(c,win); int n=h.size(); MatrixXd K(n,n); MatrixXd Y(n,3); for(int i=0;i<n;i++){Y.row(i)=(h[i].second-c.s.p).transpose(); for(int j=0;j<n;j++){double d=(h[i].first-h[j].first)/ls; K(i,j)=sf*sf*exp(-.5*d*d)+(i==j?sn*sn:0);}} MatrixXd al=K.llt().solve(Y); for(size_t k=0;k<o.size();k++){RowVectorXd ks(n); for(int i=0;i<n;i++){double d=(HZ[k]-h[i].first)/ls; ks(i)=sf*sf*exp(-.5*d*d);} o[k]=c.s.p+(ks*al).transpose();}};}
int main(int ac,char**av){ // bench <dir of recordings> : prints one row per case and method config
 std::string Gd=av[1]; struct D{const char*r,*st;int dev;const char*side;}; vector<D> ds={{"a","20261119-205843",0,"L"},{"a","20261119-205843",1,"R"},{"b","20261119-211827",0,"R"},{"b","20261119-211827",1,"L"}};
 vector<vector<S>> H(4); vector<vector<I>> Im(4); vector<Case> cs; vector<vector<int>> tr;
 for(int d=0;d<4;d++){ T0=d<2?21306000000000LL:22500000000000LL; H[d]=loadS((std::string(ds[d].r)+".solves").c_str(),ds[d].dev); Im[d]=loadI((Gd+"/sense-"+ds[d].st+"-"+ds[d].side+".csv").c_str()); double nx=-1e9; auto&h=H[d]; auto&m=Im[d];
  for(int i=12;i<(int)h.size()-5;i++){ if(h[i].t<nx||h[i].t-h[i-6].t>.15)continue; int j=std::upper_bound(m.begin(),m.end(),h[i].t,[](double t,const I&x){return t<x.t;})-m.begin(); if(j<2||j>=(int)m.size()-20)continue; vector<int> tt; for(double z:HZ){int k=std::lower_bound(h.begin(),h.end(),h[i].t+z-1e-9,[](const S&x,double t){return x.t<t;})-h.begin(); int best=-1; for(int q=k-1;q<=k;q++)if(q>=0&&q<(int)h.size()&&fabs(h[q].t-h[i].t-z)<.0095&&(best<0||fabs(h[q].t-h[i].t-z)<fabs(h[best].t-h[i].t-z)))best=q; tt.push_back(best);} if(std::count(tt.begin(),tt.end(),-1)==(int)tt.size())continue; cs.push_back({d,i,h[i],&m[j],(int)m.size()-j,&H[d]}); tr.push_back(tt); nx=h[i].t+.2; } }
 std::map<std::string,F> M; Imu dr; dr.mid=false; Imu mid; Imu s1=mid; s1.calib=1; Imu s2=mid; s2.calib=2; Imu s3=mid; s3.calib=3; Imu d1=dr; d1.calib=1;
 M["hold"]=hold(); M["today"]=drv(.15,.15,0,dr); M["change"]=drv(.15,.03,.10,dr); M["const_vel"]=cvel(0); M["imu_driver"]=imu(dr); M["imu_mid"]=imu(mid); M["imu_mid_scale1"]=imu(s1); M["imu_mid_nocal"]=imu(s2); M["imu_mid_clamp"]=imu(s3); M["imu_driver_scale1"]=imu(d1);
 char n[200]; (void)mid; M["hold_tau.05"]=cvel(.05);
 for(double cut:{0.,.03,.05,.07,.1,.15})for(double tau:{0.,.03,.06})for(double L:{.1,.15,.2,.25,.3,.4,.5}){sprintf(n,"cut_swing|cut%g tau%g L%g",cut,tau,L);M[n]=drv(cut,tau,L,dr);}
 for(double cut:{.05,.07,.1,.15})for(double tau:{0.,.03,.06}){sprintf(n,"cut_only|cut%g tau%g",cut,tau);M[n]=drv(cut,tau,0,dr);}
 for(double tau:{0.,.03,.06,.1})for(double L:{.1,.15,.2,.25,.3,.4}){sprintf(n,"swing_only|tau%g L%g",tau,L);M[n]=drv(-1,tau,L,dr);}
 for(double sv:{.1,.15,.3})for(double sa:{2.,5.,10.})for(double sm:{.05,.1,.2})for(double T:{.08,.15})for(double tau:{0.,.03})for(double L:{.15,.2,.25,.3})for(int sc:{0,1}){ B b{sv,sa,.005,sm,T,tau,L,(bool)sc,false,dr}; sprintf(n,"blend|sv%g sa%g sm%g T%g tau%g L%g sc%d",sv,sa,sm,T,tau,L,sc);M[n]=blend(b);}
 for(double sa:{5.,15.,40.})for(double pmax:{.05,.1,.3})for(double pm:{.02,.06,.12})for(double Tr:{.1})for(double sv:{.1,.3,1.})for(double L:{.15,.2,.25,.3}){R_ b{sa,.1,pm,std::max(pmax,pm),Tr,sv,L,60,false,dr}; sprintf(n,"regulator|sa%g pm%g pmax%g Tr%g sv%g L%g",sa,pm,pmax,Tr,sv,L);M[n]=reg(b);}
 for(double q1:{1.,10.})for(double q2:{10.,50.,300.})for(double st:{.6,.8,.9})for(double q0:{1e-4,1e-2,.1}){sprintf(n,"imm|q%g/%g/%g stay%g",q0,q1,q2,st);M[n]=imm(q0,q1,q2,st);}
 FILE*fc=fopen("cases.csv","w"); for(size_t i=0;i<cs.size();i++){auto&c=cs[i];fprintf(fc,"%zu,%d,%.4f",i,c.ds,c.s.t); for(int k:tr[i]){ // motion between the loss and the horizon
   if(k<0){fprintf(fc,",-1,0,0,0,0");continue;} auto&h=H[c.ds]; double vm=0,path=0,rev=0,wm=0; for(int q=c.i0;q<=k;q++){vm=std::max(vm,h[q].v.norm()); if(q>c.i0)path+=(h[q].p-h[q-1].p).norm(); if(h[q].v.norm()>.5){for(int z=q+1;z<=k&&h[z].t-h[q].t<.2;z++)if(h[z].v.norm()>.5&&h[z].v.dot(h[q].v)<0)rev=1;}} double ang=h[k].q.angularDistance(c.s.q)*57.2958; fprintf(fc,",%.3f,%.4f,%.0f,%.1f,%.4f",vm,path,rev,ang,(h[k].p-c.s.p).norm()); } fprintf(fc,"\n");} fclose(fc);
 FILE*fe=fopen("err.bin","wb"); FILE*fn=fopen("names.txt","w"); Out o(HZ.size()); for(auto&m:M){ auto a=std::chrono::steady_clock::now(); vector<float> e; for(size_t i=0;i<cs.size();i++){ m.second(cs[i],o,nullptr); for(size_t h=0;h<HZ.size();h++)e.push_back(tr[i][h]<0?NAN:(float)((o[h]-H[cs[i].ds][tr[i][h]].p).norm())); } double us=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-a).count()/cs.size(); fwrite(e.data(),4,e.size(),fe); fprintf(fn,"%s\t%.2f\n",m.first.c_str(),us); } fclose(fe);fclose(fn);
 // rotation error of the gyro
 vector<vector<double>> re(HZ.size()*2); for(size_t i=0;i<cs.size();i++){vector<Q> q(HZ.size()); imu(mid)(cs[i],o,&q); for(size_t h=0;h<HZ.size();h++)if(tr[i][h]>=0)re[h+(cs[i].ds/2)*HZ.size()].push_back(q[h].angularDistance(H[cs[i].ds][tr[i][h]].q)*57.2958);} for(int r=0;r<2;r++){printf("gyro rotation error deg (%s) p50/p90:",r?"fast":"calm"); for(size_t h=0;h<HZ.size();h++){auto&v=re[h+r*HZ.size()];std::sort(v.begin(),v.end());printf(" %g s %.1f/%.1f",HZ[h],v[v.size()/2],v[v.size()*9/10]);}printf("\n");}
 FILE*ff=fopen("feat.bin","wb"); for(size_t i=0;i<cs.size();i++){ for(double cut:{.05,.1}){ V3 b=cs[i].s.p,v=cs[i].s.v; Q q0=cs[i].s.q; bool got=false; run(cs[i],dr,[&](St&x,int h,double){double t=h>=0?HZ[h]:x.t-cs[i].s.t; if(t<=cut+1e-9){b=x.p;v=x.v;q0=x.q;} if(h>=0){ Matrix3d D=x.q.toRotationMatrix()-q0.toRotationMatrix(); V3 tp=tr[i][h]<0?V3(NAN,NAN,NAN):H[cs[i].ds][tr[i][h]].p; float o[21]; for(int a=0;a<3;a++){o[a]=tp(a);o[3+a]=b(a);o[6+a]=v(a);o[9+a]=x.w(a);} for(int a=0;a<9;a++)o[12+a]=D(a/3,a%3); fwrite(o,4,21,ff);} }); (void)got; } } fclose(ff);
 printf("%zu cases, %zu method settings\n",cs.size(),M.size()); }

#pragma once
#include <cmath>

namespace o2coop {

// Row vectors. Only a relative rotation crosses the game/render thread boundary.
// The shared pivot, camera and the entire rigid head still come from GPU b0/b1.
struct CollarPose {
    float rows[3][4]{{1,0,0,0},{0,1,0,0},{0,0,1,0}};
};

namespace collar {
struct Matrix { float m[4][4]{}; };
static_assert(sizeof(Matrix)==64 && sizeof(CollarPose)==48);

inline float dot(const float* a, const float* b) {
    return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];
}
inline bool normalize(float* a) {
    const float d=dot(a,a);
    if (!std::isfinite(d) || d<.25f || d>4.f) return false;
    const float s=1.f/std::sqrt(d);
    for (int k=0;k<3;++k) a[k]*=s;
    return true;
}
inline void cross(const float* a,const float* b,float* c) {
    c[0]=a[1]*b[2]-a[2]*b[1];
    c[1]=a[2]*b[0]-a[0]*b[2];
    c[2]=a[0]*b[1]-a[1]*b[0];
}
inline bool rotation(const Matrix& mat,CollarPose& out) {
    if (!(std::fabs(mat.m[3][3]-1.f)<.001f)) return false;
    for (int i=0;i<3;++i) {
        if (!(std::fabs(mat.m[i][3])<.001f)) return false;
        for (int j=0;j<3;++j) out.rows[i][j]=mat.m[i][j];
        if (!normalize(out.rows[i])) return false;
        for (int j=0;j<i;++j)
            if (std::fabs(dot(out.rows[i],out.rows[j]))>.005f) return false;
    }
    float z[3];
    cross(out.rows[0],out.rows[1],z);
    return dot(z,out.rows[2])>.995f;
}
inline CollarPose transpose(const CollarPose& a) {
    CollarPose r;
    for(int i=0;i<3;++i) for(int j=0;j<3;++j) r.rows[i][j]=a.rows[j][i];
    return r;
}
inline CollarPose mul(const CollarPose& a,const CollarPose& b) {
    CollarPose r;
    const auto t=transpose(b);
    for(int i=0;i<3;++i) for(int j=0;j<3;++j) r.rows[i][j]=dot(a.rows[i],t.rows[j]);
    return r;
}

// The head is a direct child of the neck. Both skinning transforms take
// the bind head joint to the same point. Factor out the common transform,
// leaving neck movement in the same forward/right/up basis as VSMain.
inline bool relative(const Matrix& invHead,const Matrix& invNeck,const Matrix& head,
                     const Matrix& neck,const Matrix& carrier,CollarPose& out) {
    CollarPose ih,in,h,n,c;
    if (!rotation(invHead,ih) || !rotation(invNeck,in) || !rotation(head,h) ||
        !rotation(neck,n) || !rotation(carrier,c)) return false;
    CollarPose p;
    for (int i=0;i<3;++i) {
        p.rows[0][i]=.917f*c.rows[0][i]+.399f*c.rows[1][i]+.003f*c.rows[2][i];
        p.rows[1][i]=.007f*c.rows[1][i]-c.rows[2][i];
    }
    if (!normalize(p.rows[0])) return false;
    cross(p.rows[0],p.rows[1],p.rows[2]);
    if (!normalize(p.rows[2])) return false;
    cross(p.rows[2],p.rows[0],p.rows[1]);
    const auto delta=mul(transpose(mul(ih,h)),mul(in,n));
    // Reject a broken bind or a flipped pose instead of twisting the collar.
    if (delta.rows[0][0]+delta.rows[1][1]+delta.rows[2][2]<0.f) return false;
    out=mul(mul(p,delta),transpose(p));
    return true;
}
} // namespace collar
} // namespace o2coop

#include "car.h"

namespace {
#define DIM 9
#define EDIM 9
#define MEDIM 9
typedef void (*Hfun)(double *, double *, double *);

double mass;

void set_mass(double x){ mass = x;}

double rotational_inertia;

void set_rotational_inertia(double x){ rotational_inertia = x;}

double center_to_front;

void set_center_to_front(double x){ center_to_front = x;}

double center_to_rear;

void set_center_to_rear(double x){ center_to_rear = x;}

double stiffness_front;

void set_stiffness_front(double x){ stiffness_front = x;}

double stiffness_rear;

void set_stiffness_rear(double x){ stiffness_rear = x;}
const static double MAHA_THRESH_25 = 3.8414588206941227;
const static double MAHA_THRESH_24 = 5.991464547107981;
const static double MAHA_THRESH_30 = 3.8414588206941227;
const static double MAHA_THRESH_26 = 3.8414588206941227;
const static double MAHA_THRESH_27 = 3.8414588206941227;
const static double MAHA_THRESH_29 = 3.8414588206941227;
const static double MAHA_THRESH_28 = 3.8414588206941227;
const static double MAHA_THRESH_31 = 3.8414588206941227;

/******************************************************************************
 *                      Code generated with SymPy 1.14.0                      *
 *                                                                            *
 *              See http://www.sympy.org/ for more information.               *
 *                                                                            *
 *                         This file is part of 'ekf'                         *
 ******************************************************************************/
void err_fun(double *nom_x, double *delta_x, double *out_2882609631532206959) {
   out_2882609631532206959[0] = delta_x[0] + nom_x[0];
   out_2882609631532206959[1] = delta_x[1] + nom_x[1];
   out_2882609631532206959[2] = delta_x[2] + nom_x[2];
   out_2882609631532206959[3] = delta_x[3] + nom_x[3];
   out_2882609631532206959[4] = delta_x[4] + nom_x[4];
   out_2882609631532206959[5] = delta_x[5] + nom_x[5];
   out_2882609631532206959[6] = delta_x[6] + nom_x[6];
   out_2882609631532206959[7] = delta_x[7] + nom_x[7];
   out_2882609631532206959[8] = delta_x[8] + nom_x[8];
}
void inv_err_fun(double *nom_x, double *true_x, double *out_1297195964322984124) {
   out_1297195964322984124[0] = -nom_x[0] + true_x[0];
   out_1297195964322984124[1] = -nom_x[1] + true_x[1];
   out_1297195964322984124[2] = -nom_x[2] + true_x[2];
   out_1297195964322984124[3] = -nom_x[3] + true_x[3];
   out_1297195964322984124[4] = -nom_x[4] + true_x[4];
   out_1297195964322984124[5] = -nom_x[5] + true_x[5];
   out_1297195964322984124[6] = -nom_x[6] + true_x[6];
   out_1297195964322984124[7] = -nom_x[7] + true_x[7];
   out_1297195964322984124[8] = -nom_x[8] + true_x[8];
}
void H_mod_fun(double *state, double *out_1273458296049811359) {
   out_1273458296049811359[0] = 1.0;
   out_1273458296049811359[1] = 0.0;
   out_1273458296049811359[2] = 0.0;
   out_1273458296049811359[3] = 0.0;
   out_1273458296049811359[4] = 0.0;
   out_1273458296049811359[5] = 0.0;
   out_1273458296049811359[6] = 0.0;
   out_1273458296049811359[7] = 0.0;
   out_1273458296049811359[8] = 0.0;
   out_1273458296049811359[9] = 0.0;
   out_1273458296049811359[10] = 1.0;
   out_1273458296049811359[11] = 0.0;
   out_1273458296049811359[12] = 0.0;
   out_1273458296049811359[13] = 0.0;
   out_1273458296049811359[14] = 0.0;
   out_1273458296049811359[15] = 0.0;
   out_1273458296049811359[16] = 0.0;
   out_1273458296049811359[17] = 0.0;
   out_1273458296049811359[18] = 0.0;
   out_1273458296049811359[19] = 0.0;
   out_1273458296049811359[20] = 1.0;
   out_1273458296049811359[21] = 0.0;
   out_1273458296049811359[22] = 0.0;
   out_1273458296049811359[23] = 0.0;
   out_1273458296049811359[24] = 0.0;
   out_1273458296049811359[25] = 0.0;
   out_1273458296049811359[26] = 0.0;
   out_1273458296049811359[27] = 0.0;
   out_1273458296049811359[28] = 0.0;
   out_1273458296049811359[29] = 0.0;
   out_1273458296049811359[30] = 1.0;
   out_1273458296049811359[31] = 0.0;
   out_1273458296049811359[32] = 0.0;
   out_1273458296049811359[33] = 0.0;
   out_1273458296049811359[34] = 0.0;
   out_1273458296049811359[35] = 0.0;
   out_1273458296049811359[36] = 0.0;
   out_1273458296049811359[37] = 0.0;
   out_1273458296049811359[38] = 0.0;
   out_1273458296049811359[39] = 0.0;
   out_1273458296049811359[40] = 1.0;
   out_1273458296049811359[41] = 0.0;
   out_1273458296049811359[42] = 0.0;
   out_1273458296049811359[43] = 0.0;
   out_1273458296049811359[44] = 0.0;
   out_1273458296049811359[45] = 0.0;
   out_1273458296049811359[46] = 0.0;
   out_1273458296049811359[47] = 0.0;
   out_1273458296049811359[48] = 0.0;
   out_1273458296049811359[49] = 0.0;
   out_1273458296049811359[50] = 1.0;
   out_1273458296049811359[51] = 0.0;
   out_1273458296049811359[52] = 0.0;
   out_1273458296049811359[53] = 0.0;
   out_1273458296049811359[54] = 0.0;
   out_1273458296049811359[55] = 0.0;
   out_1273458296049811359[56] = 0.0;
   out_1273458296049811359[57] = 0.0;
   out_1273458296049811359[58] = 0.0;
   out_1273458296049811359[59] = 0.0;
   out_1273458296049811359[60] = 1.0;
   out_1273458296049811359[61] = 0.0;
   out_1273458296049811359[62] = 0.0;
   out_1273458296049811359[63] = 0.0;
   out_1273458296049811359[64] = 0.0;
   out_1273458296049811359[65] = 0.0;
   out_1273458296049811359[66] = 0.0;
   out_1273458296049811359[67] = 0.0;
   out_1273458296049811359[68] = 0.0;
   out_1273458296049811359[69] = 0.0;
   out_1273458296049811359[70] = 1.0;
   out_1273458296049811359[71] = 0.0;
   out_1273458296049811359[72] = 0.0;
   out_1273458296049811359[73] = 0.0;
   out_1273458296049811359[74] = 0.0;
   out_1273458296049811359[75] = 0.0;
   out_1273458296049811359[76] = 0.0;
   out_1273458296049811359[77] = 0.0;
   out_1273458296049811359[78] = 0.0;
   out_1273458296049811359[79] = 0.0;
   out_1273458296049811359[80] = 1.0;
}
void f_fun(double *state, double dt, double *out_7709776101845477557) {
   out_7709776101845477557[0] = state[0];
   out_7709776101845477557[1] = state[1];
   out_7709776101845477557[2] = state[2];
   out_7709776101845477557[3] = state[3];
   out_7709776101845477557[4] = state[4];
   out_7709776101845477557[5] = dt*((-state[4] + (-center_to_front*stiffness_front*state[0] + center_to_rear*stiffness_rear*state[0])/(mass*state[4]))*state[6] - 9.8000000000000007*state[8] + stiffness_front*(-state[2] - state[3] + state[7])*state[0]/(mass*state[1]) + (-stiffness_front*state[0] - stiffness_rear*state[0])*state[5]/(mass*state[4])) + state[5];
   out_7709776101845477557[6] = dt*(center_to_front*stiffness_front*(-state[2] - state[3] + state[7])*state[0]/(rotational_inertia*state[1]) + (-center_to_front*stiffness_front*state[0] + center_to_rear*stiffness_rear*state[0])*state[5]/(rotational_inertia*state[4]) + (-pow(center_to_front, 2)*stiffness_front*state[0] - pow(center_to_rear, 2)*stiffness_rear*state[0])*state[6]/(rotational_inertia*state[4])) + state[6];
   out_7709776101845477557[7] = state[7];
   out_7709776101845477557[8] = state[8];
}
void F_fun(double *state, double dt, double *out_7477749570094363271) {
   out_7477749570094363271[0] = 1;
   out_7477749570094363271[1] = 0;
   out_7477749570094363271[2] = 0;
   out_7477749570094363271[3] = 0;
   out_7477749570094363271[4] = 0;
   out_7477749570094363271[5] = 0;
   out_7477749570094363271[6] = 0;
   out_7477749570094363271[7] = 0;
   out_7477749570094363271[8] = 0;
   out_7477749570094363271[9] = 0;
   out_7477749570094363271[10] = 1;
   out_7477749570094363271[11] = 0;
   out_7477749570094363271[12] = 0;
   out_7477749570094363271[13] = 0;
   out_7477749570094363271[14] = 0;
   out_7477749570094363271[15] = 0;
   out_7477749570094363271[16] = 0;
   out_7477749570094363271[17] = 0;
   out_7477749570094363271[18] = 0;
   out_7477749570094363271[19] = 0;
   out_7477749570094363271[20] = 1;
   out_7477749570094363271[21] = 0;
   out_7477749570094363271[22] = 0;
   out_7477749570094363271[23] = 0;
   out_7477749570094363271[24] = 0;
   out_7477749570094363271[25] = 0;
   out_7477749570094363271[26] = 0;
   out_7477749570094363271[27] = 0;
   out_7477749570094363271[28] = 0;
   out_7477749570094363271[29] = 0;
   out_7477749570094363271[30] = 1;
   out_7477749570094363271[31] = 0;
   out_7477749570094363271[32] = 0;
   out_7477749570094363271[33] = 0;
   out_7477749570094363271[34] = 0;
   out_7477749570094363271[35] = 0;
   out_7477749570094363271[36] = 0;
   out_7477749570094363271[37] = 0;
   out_7477749570094363271[38] = 0;
   out_7477749570094363271[39] = 0;
   out_7477749570094363271[40] = 1;
   out_7477749570094363271[41] = 0;
   out_7477749570094363271[42] = 0;
   out_7477749570094363271[43] = 0;
   out_7477749570094363271[44] = 0;
   out_7477749570094363271[45] = dt*(stiffness_front*(-state[2] - state[3] + state[7])/(mass*state[1]) + (-stiffness_front - stiffness_rear)*state[5]/(mass*state[4]) + (-center_to_front*stiffness_front + center_to_rear*stiffness_rear)*state[6]/(mass*state[4]));
   out_7477749570094363271[46] = -dt*stiffness_front*(-state[2] - state[3] + state[7])*state[0]/(mass*pow(state[1], 2));
   out_7477749570094363271[47] = -dt*stiffness_front*state[0]/(mass*state[1]);
   out_7477749570094363271[48] = -dt*stiffness_front*state[0]/(mass*state[1]);
   out_7477749570094363271[49] = dt*((-1 - (-center_to_front*stiffness_front*state[0] + center_to_rear*stiffness_rear*state[0])/(mass*pow(state[4], 2)))*state[6] - (-stiffness_front*state[0] - stiffness_rear*state[0])*state[5]/(mass*pow(state[4], 2)));
   out_7477749570094363271[50] = dt*(-stiffness_front*state[0] - stiffness_rear*state[0])/(mass*state[4]) + 1;
   out_7477749570094363271[51] = dt*(-state[4] + (-center_to_front*stiffness_front*state[0] + center_to_rear*stiffness_rear*state[0])/(mass*state[4]));
   out_7477749570094363271[52] = dt*stiffness_front*state[0]/(mass*state[1]);
   out_7477749570094363271[53] = -9.8000000000000007*dt;
   out_7477749570094363271[54] = dt*(center_to_front*stiffness_front*(-state[2] - state[3] + state[7])/(rotational_inertia*state[1]) + (-center_to_front*stiffness_front + center_to_rear*stiffness_rear)*state[5]/(rotational_inertia*state[4]) + (-pow(center_to_front, 2)*stiffness_front - pow(center_to_rear, 2)*stiffness_rear)*state[6]/(rotational_inertia*state[4]));
   out_7477749570094363271[55] = -center_to_front*dt*stiffness_front*(-state[2] - state[3] + state[7])*state[0]/(rotational_inertia*pow(state[1], 2));
   out_7477749570094363271[56] = -center_to_front*dt*stiffness_front*state[0]/(rotational_inertia*state[1]);
   out_7477749570094363271[57] = -center_to_front*dt*stiffness_front*state[0]/(rotational_inertia*state[1]);
   out_7477749570094363271[58] = dt*(-(-center_to_front*stiffness_front*state[0] + center_to_rear*stiffness_rear*state[0])*state[5]/(rotational_inertia*pow(state[4], 2)) - (-pow(center_to_front, 2)*stiffness_front*state[0] - pow(center_to_rear, 2)*stiffness_rear*state[0])*state[6]/(rotational_inertia*pow(state[4], 2)));
   out_7477749570094363271[59] = dt*(-center_to_front*stiffness_front*state[0] + center_to_rear*stiffness_rear*state[0])/(rotational_inertia*state[4]);
   out_7477749570094363271[60] = dt*(-pow(center_to_front, 2)*stiffness_front*state[0] - pow(center_to_rear, 2)*stiffness_rear*state[0])/(rotational_inertia*state[4]) + 1;
   out_7477749570094363271[61] = center_to_front*dt*stiffness_front*state[0]/(rotational_inertia*state[1]);
   out_7477749570094363271[62] = 0;
   out_7477749570094363271[63] = 0;
   out_7477749570094363271[64] = 0;
   out_7477749570094363271[65] = 0;
   out_7477749570094363271[66] = 0;
   out_7477749570094363271[67] = 0;
   out_7477749570094363271[68] = 0;
   out_7477749570094363271[69] = 0;
   out_7477749570094363271[70] = 1;
   out_7477749570094363271[71] = 0;
   out_7477749570094363271[72] = 0;
   out_7477749570094363271[73] = 0;
   out_7477749570094363271[74] = 0;
   out_7477749570094363271[75] = 0;
   out_7477749570094363271[76] = 0;
   out_7477749570094363271[77] = 0;
   out_7477749570094363271[78] = 0;
   out_7477749570094363271[79] = 0;
   out_7477749570094363271[80] = 1;
}
void h_25(double *state, double *unused, double *out_3502098314660416482) {
   out_3502098314660416482[0] = state[6];
}
void H_25(double *state, double *unused, double *out_7980097551747503020) {
   out_7980097551747503020[0] = 0;
   out_7980097551747503020[1] = 0;
   out_7980097551747503020[2] = 0;
   out_7980097551747503020[3] = 0;
   out_7980097551747503020[4] = 0;
   out_7980097551747503020[5] = 0;
   out_7980097551747503020[6] = 1;
   out_7980097551747503020[7] = 0;
   out_7980097551747503020[8] = 0;
}
void h_24(double *state, double *unused, double *out_2594913995438396503) {
   out_2594913995438396503[0] = state[4];
   out_2594913995438396503[1] = state[5];
}
void H_24(double *state, double *unused, double *out_5807447952742003454) {
   out_5807447952742003454[0] = 0;
   out_5807447952742003454[1] = 0;
   out_5807447952742003454[2] = 0;
   out_5807447952742003454[3] = 0;
   out_5807447952742003454[4] = 1;
   out_5807447952742003454[5] = 0;
   out_5807447952742003454[6] = 0;
   out_5807447952742003454[7] = 0;
   out_5807447952742003454[8] = 0;
   out_5807447952742003454[9] = 0;
   out_5807447952742003454[10] = 0;
   out_5807447952742003454[11] = 0;
   out_5807447952742003454[12] = 0;
   out_5807447952742003454[13] = 0;
   out_5807447952742003454[14] = 1;
   out_5807447952742003454[15] = 0;
   out_5807447952742003454[16] = 0;
   out_5807447952742003454[17] = 0;
}
void h_30(double *state, double *unused, double *out_7259853046625767507) {
   out_7259853046625767507[0] = state[4];
}
void H_30(double *state, double *unused, double *out_7948313563454799969) {
   out_7948313563454799969[0] = 0;
   out_7948313563454799969[1] = 0;
   out_7948313563454799969[2] = 0;
   out_7948313563454799969[3] = 0;
   out_7948313563454799969[4] = 1;
   out_7948313563454799969[5] = 0;
   out_7948313563454799969[6] = 0;
   out_7948313563454799969[7] = 0;
   out_7948313563454799969[8] = 0;
}
void h_26(double *state, double *unused, double *out_8582485706275086458) {
   out_8582485706275086458[0] = state[7];
}
void H_26(double *state, double *unused, double *out_4238594232873446796) {
   out_4238594232873446796[0] = 0;
   out_4238594232873446796[1] = 0;
   out_4238594232873446796[2] = 0;
   out_4238594232873446796[3] = 0;
   out_4238594232873446796[4] = 0;
   out_4238594232873446796[5] = 0;
   out_4238594232873446796[6] = 0;
   out_4238594232873446796[7] = 1;
   out_4238594232873446796[8] = 0;
}
void h_27(double *state, double *unused, double *out_1499574953000429163) {
   out_1499574953000429163[0] = state[3];
}
void H_27(double *state, double *unused, double *out_5675995292803838039) {
   out_5675995292803838039[0] = 0;
   out_5675995292803838039[1] = 0;
   out_5675995292803838039[2] = 0;
   out_5675995292803838039[3] = 1;
   out_5675995292803838039[4] = 0;
   out_5675995292803838039[5] = 0;
   out_5675995292803838039[6] = 0;
   out_5675995292803838039[7] = 0;
   out_5675995292803838039[8] = 0;
}
void h_29(double *state, double *unused, double *out_5137024481254451513) {
   out_5137024481254451513[0] = state[1];
}
void H_29(double *state, double *unused, double *out_3962632565934287006) {
   out_3962632565934287006[0] = 0;
   out_3962632565934287006[1] = 1;
   out_3962632565934287006[2] = 0;
   out_3962632565934287006[3] = 0;
   out_3962632565934287006[4] = 0;
   out_3962632565934287006[5] = 0;
   out_3962632565934287006[6] = 0;
   out_3962632565934287006[7] = 0;
   out_3962632565934287006[8] = 0;
}
void h_28(double *state, double *unused, double *out_331831151924287426) {
   out_331831151924287426[0] = state[0];
}
void H_28(double *state, double *unused, double *out_5926262837499613257) {
   out_5926262837499613257[0] = 1;
   out_5926262837499613257[1] = 0;
   out_5926262837499613257[2] = 0;
   out_5926262837499613257[3] = 0;
   out_5926262837499613257[4] = 0;
   out_5926262837499613257[5] = 0;
   out_5926262837499613257[6] = 0;
   out_5926262837499613257[7] = 0;
   out_5926262837499613257[8] = 0;
}
void h_31(double *state, double *unused, double *out_8789198563208475005) {
   out_8789198563208475005[0] = state[8];
}
void H_31(double *state, double *unused, double *out_3612386130640095320) {
   out_3612386130640095320[0] = 0;
   out_3612386130640095320[1] = 0;
   out_3612386130640095320[2] = 0;
   out_3612386130640095320[3] = 0;
   out_3612386130640095320[4] = 0;
   out_3612386130640095320[5] = 0;
   out_3612386130640095320[6] = 0;
   out_3612386130640095320[7] = 0;
   out_3612386130640095320[8] = 1;
}
#include <eigen3/Eigen/Dense>
#include <iostream>

typedef Eigen::Matrix<double, DIM, DIM, Eigen::RowMajor> DDM;
typedef Eigen::Matrix<double, EDIM, EDIM, Eigen::RowMajor> EEM;
typedef Eigen::Matrix<double, DIM, EDIM, Eigen::RowMajor> DEM;

void predict(double *in_x, double *in_P, double *in_Q, double dt) {
  typedef Eigen::Matrix<double, MEDIM, MEDIM, Eigen::RowMajor> RRM;

  double nx[DIM] = {0};
  double in_F[EDIM*EDIM] = {0};

  // functions from sympy
  f_fun(in_x, dt, nx);
  F_fun(in_x, dt, in_F);


  EEM F(in_F);
  EEM P(in_P);
  EEM Q(in_Q);

  RRM F_main = F.topLeftCorner(MEDIM, MEDIM);
  P.topLeftCorner(MEDIM, MEDIM) = (F_main * P.topLeftCorner(MEDIM, MEDIM)) * F_main.transpose();
  P.topRightCorner(MEDIM, EDIM - MEDIM) = F_main * P.topRightCorner(MEDIM, EDIM - MEDIM);
  P.bottomLeftCorner(EDIM - MEDIM, MEDIM) = P.bottomLeftCorner(EDIM - MEDIM, MEDIM) * F_main.transpose();

  P = P + dt*Q;

  // copy out state
  memcpy(in_x, nx, DIM * sizeof(double));
  memcpy(in_P, P.data(), EDIM * EDIM * sizeof(double));
}

// note: extra_args dim only correct when null space projecting
// otherwise 1
template <int ZDIM, int EADIM, bool MAHA_TEST>
void update(double *in_x, double *in_P, Hfun h_fun, Hfun H_fun, Hfun Hea_fun, double *in_z, double *in_R, double *in_ea, double MAHA_THRESHOLD) {
  typedef Eigen::Matrix<double, ZDIM, ZDIM, Eigen::RowMajor> ZZM;
  typedef Eigen::Matrix<double, ZDIM, DIM, Eigen::RowMajor> ZDM;
  typedef Eigen::Matrix<double, Eigen::Dynamic, EDIM, Eigen::RowMajor> XEM;
  //typedef Eigen::Matrix<double, EDIM, ZDIM, Eigen::RowMajor> EZM;
  typedef Eigen::Matrix<double, Eigen::Dynamic, 1> X1M;
  typedef Eigen::Matrix<double, Eigen::Dynamic, Eigen::Dynamic, Eigen::RowMajor> XXM;

  double in_hx[ZDIM] = {0};
  double in_H[ZDIM * DIM] = {0};
  double in_H_mod[EDIM * DIM] = {0};
  double delta_x[EDIM] = {0};
  double x_new[DIM] = {0};


  // state x, P
  Eigen::Matrix<double, ZDIM, 1> z(in_z);
  EEM P(in_P);
  ZZM pre_R(in_R);

  // functions from sympy
  h_fun(in_x, in_ea, in_hx);
  H_fun(in_x, in_ea, in_H);
  ZDM pre_H(in_H);

  // get y (y = z - hx)
  Eigen::Matrix<double, ZDIM, 1> pre_y(in_hx); pre_y = z - pre_y;
  X1M y; XXM H; XXM R;
  if (Hea_fun){
    typedef Eigen::Matrix<double, ZDIM, EADIM, Eigen::RowMajor> ZAM;
    double in_Hea[ZDIM * EADIM] = {0};
    Hea_fun(in_x, in_ea, in_Hea);
    ZAM Hea(in_Hea);
    XXM A = Hea.transpose().fullPivLu().kernel();


    y = A.transpose() * pre_y;
    H = A.transpose() * pre_H;
    R = A.transpose() * pre_R * A;
  } else {
    y = pre_y;
    H = pre_H;
    R = pre_R;
  }
  // get modified H
  H_mod_fun(in_x, in_H_mod);
  DEM H_mod(in_H_mod);
  XEM H_err = H * H_mod;

  // Do mahalobis distance test
  if (MAHA_TEST){
    XXM a = (H_err * P * H_err.transpose() + R).inverse();
    double maha_dist = y.transpose() * a * y;
    if (maha_dist > MAHA_THRESHOLD){
      R = 1.0e16 * R;
    }
  }

  // Outlier resilient weighting
  double weight = 1;//(1.5)/(1 + y.squaredNorm()/R.sum());

  // kalman gains and I_KH
  XXM S = ((H_err * P) * H_err.transpose()) + R/weight;
  XEM KT = S.fullPivLu().solve(H_err * P.transpose());
  //EZM K = KT.transpose(); TODO: WHY DOES THIS NOT COMPILE?
  //EZM K = S.fullPivLu().solve(H_err * P.transpose()).transpose();
  //std::cout << "Here is the matrix rot:\n" << K << std::endl;
  EEM I_KH = Eigen::Matrix<double, EDIM, EDIM>::Identity() - (KT.transpose() * H_err);

  // update state by injecting dx
  Eigen::Matrix<double, EDIM, 1> dx(delta_x);
  dx  = (KT.transpose() * y);
  memcpy(delta_x, dx.data(), EDIM * sizeof(double));
  err_fun(in_x, delta_x, x_new);
  Eigen::Matrix<double, DIM, 1> x(x_new);

  // update cov
  P = ((I_KH * P) * I_KH.transpose()) + ((KT.transpose() * R) * KT);

  // copy out state
  memcpy(in_x, x.data(), DIM * sizeof(double));
  memcpy(in_P, P.data(), EDIM * EDIM * sizeof(double));
  memcpy(in_z, y.data(), y.rows() * sizeof(double));
}




}
extern "C" {

void car_update_25(double *in_x, double *in_P, double *in_z, double *in_R, double *in_ea) {
  update<1, 3, 0>(in_x, in_P, h_25, H_25, NULL, in_z, in_R, in_ea, MAHA_THRESH_25);
}
void car_update_24(double *in_x, double *in_P, double *in_z, double *in_R, double *in_ea) {
  update<2, 3, 0>(in_x, in_P, h_24, H_24, NULL, in_z, in_R, in_ea, MAHA_THRESH_24);
}
void car_update_30(double *in_x, double *in_P, double *in_z, double *in_R, double *in_ea) {
  update<1, 3, 0>(in_x, in_P, h_30, H_30, NULL, in_z, in_R, in_ea, MAHA_THRESH_30);
}
void car_update_26(double *in_x, double *in_P, double *in_z, double *in_R, double *in_ea) {
  update<1, 3, 0>(in_x, in_P, h_26, H_26, NULL, in_z, in_R, in_ea, MAHA_THRESH_26);
}
void car_update_27(double *in_x, double *in_P, double *in_z, double *in_R, double *in_ea) {
  update<1, 3, 0>(in_x, in_P, h_27, H_27, NULL, in_z, in_R, in_ea, MAHA_THRESH_27);
}
void car_update_29(double *in_x, double *in_P, double *in_z, double *in_R, double *in_ea) {
  update<1, 3, 0>(in_x, in_P, h_29, H_29, NULL, in_z, in_R, in_ea, MAHA_THRESH_29);
}
void car_update_28(double *in_x, double *in_P, double *in_z, double *in_R, double *in_ea) {
  update<1, 3, 0>(in_x, in_P, h_28, H_28, NULL, in_z, in_R, in_ea, MAHA_THRESH_28);
}
void car_update_31(double *in_x, double *in_P, double *in_z, double *in_R, double *in_ea) {
  update<1, 3, 0>(in_x, in_P, h_31, H_31, NULL, in_z, in_R, in_ea, MAHA_THRESH_31);
}
void car_err_fun(double *nom_x, double *delta_x, double *out_2882609631532206959) {
  err_fun(nom_x, delta_x, out_2882609631532206959);
}
void car_inv_err_fun(double *nom_x, double *true_x, double *out_1297195964322984124) {
  inv_err_fun(nom_x, true_x, out_1297195964322984124);
}
void car_H_mod_fun(double *state, double *out_1273458296049811359) {
  H_mod_fun(state, out_1273458296049811359);
}
void car_f_fun(double *state, double dt, double *out_7709776101845477557) {
  f_fun(state,  dt, out_7709776101845477557);
}
void car_F_fun(double *state, double dt, double *out_7477749570094363271) {
  F_fun(state,  dt, out_7477749570094363271);
}
void car_h_25(double *state, double *unused, double *out_3502098314660416482) {
  h_25(state, unused, out_3502098314660416482);
}
void car_H_25(double *state, double *unused, double *out_7980097551747503020) {
  H_25(state, unused, out_7980097551747503020);
}
void car_h_24(double *state, double *unused, double *out_2594913995438396503) {
  h_24(state, unused, out_2594913995438396503);
}
void car_H_24(double *state, double *unused, double *out_5807447952742003454) {
  H_24(state, unused, out_5807447952742003454);
}
void car_h_30(double *state, double *unused, double *out_7259853046625767507) {
  h_30(state, unused, out_7259853046625767507);
}
void car_H_30(double *state, double *unused, double *out_7948313563454799969) {
  H_30(state, unused, out_7948313563454799969);
}
void car_h_26(double *state, double *unused, double *out_8582485706275086458) {
  h_26(state, unused, out_8582485706275086458);
}
void car_H_26(double *state, double *unused, double *out_4238594232873446796) {
  H_26(state, unused, out_4238594232873446796);
}
void car_h_27(double *state, double *unused, double *out_1499574953000429163) {
  h_27(state, unused, out_1499574953000429163);
}
void car_H_27(double *state, double *unused, double *out_5675995292803838039) {
  H_27(state, unused, out_5675995292803838039);
}
void car_h_29(double *state, double *unused, double *out_5137024481254451513) {
  h_29(state, unused, out_5137024481254451513);
}
void car_H_29(double *state, double *unused, double *out_3962632565934287006) {
  H_29(state, unused, out_3962632565934287006);
}
void car_h_28(double *state, double *unused, double *out_331831151924287426) {
  h_28(state, unused, out_331831151924287426);
}
void car_H_28(double *state, double *unused, double *out_5926262837499613257) {
  H_28(state, unused, out_5926262837499613257);
}
void car_h_31(double *state, double *unused, double *out_8789198563208475005) {
  h_31(state, unused, out_8789198563208475005);
}
void car_H_31(double *state, double *unused, double *out_3612386130640095320) {
  H_31(state, unused, out_3612386130640095320);
}
void car_predict(double *in_x, double *in_P, double *in_Q, double dt) {
  predict(in_x, in_P, in_Q, dt);
}
void car_set_mass(double x) {
  set_mass(x);
}
void car_set_rotational_inertia(double x) {
  set_rotational_inertia(x);
}
void car_set_center_to_front(double x) {
  set_center_to_front(x);
}
void car_set_center_to_rear(double x) {
  set_center_to_rear(x);
}
void car_set_stiffness_front(double x) {
  set_stiffness_front(x);
}
void car_set_stiffness_rear(double x) {
  set_stiffness_rear(x);
}
}

const EKF car = {
  .name = "car",
  .kinds = { 25, 24, 30, 26, 27, 29, 28, 31 },
  .feature_kinds = {  },
  .f_fun = car_f_fun,
  .F_fun = car_F_fun,
  .err_fun = car_err_fun,
  .inv_err_fun = car_inv_err_fun,
  .H_mod_fun = car_H_mod_fun,
  .predict = car_predict,
  .hs = {
    { 25, car_h_25 },
    { 24, car_h_24 },
    { 30, car_h_30 },
    { 26, car_h_26 },
    { 27, car_h_27 },
    { 29, car_h_29 },
    { 28, car_h_28 },
    { 31, car_h_31 },
  },
  .Hs = {
    { 25, car_H_25 },
    { 24, car_H_24 },
    { 30, car_H_30 },
    { 26, car_H_26 },
    { 27, car_H_27 },
    { 29, car_H_29 },
    { 28, car_H_28 },
    { 31, car_H_31 },
  },
  .updates = {
    { 25, car_update_25 },
    { 24, car_update_24 },
    { 30, car_update_30 },
    { 26, car_update_26 },
    { 27, car_update_27 },
    { 29, car_update_29 },
    { 28, car_update_28 },
    { 31, car_update_31 },
  },
  .Hes = {
  },
  .sets = {
    { "mass", car_set_mass },
    { "rotational_inertia", car_set_rotational_inertia },
    { "center_to_front", car_set_center_to_front },
    { "center_to_rear", car_set_center_to_rear },
    { "stiffness_front", car_set_stiffness_front },
    { "stiffness_rear", car_set_stiffness_rear },
  },
  .extra_routines = {
  },
};

ekf_init(car);

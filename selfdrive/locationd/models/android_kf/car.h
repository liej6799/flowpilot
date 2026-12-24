#pragma once
#include "rednose/helpers/common_ekf.h"
extern "C" {
void car_update_25(double *in_x, double *in_P, double *in_z, double *in_R, double *in_ea);
void car_update_24(double *in_x, double *in_P, double *in_z, double *in_R, double *in_ea);
void car_update_30(double *in_x, double *in_P, double *in_z, double *in_R, double *in_ea);
void car_update_26(double *in_x, double *in_P, double *in_z, double *in_R, double *in_ea);
void car_update_27(double *in_x, double *in_P, double *in_z, double *in_R, double *in_ea);
void car_update_29(double *in_x, double *in_P, double *in_z, double *in_R, double *in_ea);
void car_update_28(double *in_x, double *in_P, double *in_z, double *in_R, double *in_ea);
void car_update_31(double *in_x, double *in_P, double *in_z, double *in_R, double *in_ea);
void car_err_fun(double *nom_x, double *delta_x, double *out_2882609631532206959);
void car_inv_err_fun(double *nom_x, double *true_x, double *out_1297195964322984124);
void car_H_mod_fun(double *state, double *out_1273458296049811359);
void car_f_fun(double *state, double dt, double *out_7709776101845477557);
void car_F_fun(double *state, double dt, double *out_7477749570094363271);
void car_h_25(double *state, double *unused, double *out_3502098314660416482);
void car_H_25(double *state, double *unused, double *out_7980097551747503020);
void car_h_24(double *state, double *unused, double *out_2594913995438396503);
void car_H_24(double *state, double *unused, double *out_5807447952742003454);
void car_h_30(double *state, double *unused, double *out_7259853046625767507);
void car_H_30(double *state, double *unused, double *out_7948313563454799969);
void car_h_26(double *state, double *unused, double *out_8582485706275086458);
void car_H_26(double *state, double *unused, double *out_4238594232873446796);
void car_h_27(double *state, double *unused, double *out_1499574953000429163);
void car_H_27(double *state, double *unused, double *out_5675995292803838039);
void car_h_29(double *state, double *unused, double *out_5137024481254451513);
void car_H_29(double *state, double *unused, double *out_3962632565934287006);
void car_h_28(double *state, double *unused, double *out_331831151924287426);
void car_H_28(double *state, double *unused, double *out_5926262837499613257);
void car_h_31(double *state, double *unused, double *out_8789198563208475005);
void car_H_31(double *state, double *unused, double *out_3612386130640095320);
void car_predict(double *in_x, double *in_P, double *in_Q, double dt);
void car_set_mass(double x);
void car_set_rotational_inertia(double x);
void car_set_center_to_front(double x);
void car_set_center_to_rear(double x);
void car_set_stiffness_front(double x);
void car_set_stiffness_rear(double x);
}
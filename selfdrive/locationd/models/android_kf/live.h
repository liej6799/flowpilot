#pragma once
#include "rednose/helpers/common_ekf.h"
extern "C" {
void live_update_4(double *in_x, double *in_P, double *in_z, double *in_R, double *in_ea);
void live_update_9(double *in_x, double *in_P, double *in_z, double *in_R, double *in_ea);
void live_update_10(double *in_x, double *in_P, double *in_z, double *in_R, double *in_ea);
void live_update_12(double *in_x, double *in_P, double *in_z, double *in_R, double *in_ea);
void live_update_35(double *in_x, double *in_P, double *in_z, double *in_R, double *in_ea);
void live_update_32(double *in_x, double *in_P, double *in_z, double *in_R, double *in_ea);
void live_update_13(double *in_x, double *in_P, double *in_z, double *in_R, double *in_ea);
void live_update_14(double *in_x, double *in_P, double *in_z, double *in_R, double *in_ea);
void live_update_33(double *in_x, double *in_P, double *in_z, double *in_R, double *in_ea);
void live_H(double *in_vec, double *out_2180697281261058681);
void live_err_fun(double *nom_x, double *delta_x, double *out_5973550351175232229);
void live_inv_err_fun(double *nom_x, double *true_x, double *out_5434650923566069722);
void live_H_mod_fun(double *state, double *out_945463225139464287);
void live_f_fun(double *state, double dt, double *out_5281240298509638991);
void live_F_fun(double *state, double dt, double *out_2429813322574475739);
void live_h_4(double *state, double *unused, double *out_3376938559914497740);
void live_H_4(double *state, double *unused, double *out_5399642463492555446);
void live_h_9(double *state, double *unused, double *out_5461470715572302932);
void live_H_9(double *state, double *unused, double *out_5640832110122146091);
void live_h_10(double *state, double *unused, double *out_4868723248470445308);
void live_H_10(double *state, double *unused, double *out_1058465883617580390);
void live_h_12(double *state, double *unused, double *out_5568875904726841980);
void live_H_12(double *state, double *unused, double *out_8027645202185034375);
void live_h_35(double *state, double *unused, double *out_6176587902664206063);
void live_H_35(double *state, double *unused, double *out_5282082169860020666);
void live_h_32(double *state, double *unused, double *out_8448586594283263844);
void live_H_32(double *state, double *unused, double *out_3341243832527011865);
void live_h_13(double *state, double *unused, double *out_6361308660166601743);
void live_H_13(double *state, double *unused, double *out_6579403244767954840);
void live_h_14(double *state, double *unused, double *out_5461470715572302932);
void live_H_14(double *state, double *unused, double *out_5640832110122146091);
void live_h_33(double *state, double *unused, double *out_3628137874133378045);
void live_H_33(double *state, double *unused, double *out_2131525165221163062);
void live_predict(double *in_x, double *in_P, double *in_Q, double dt);
}
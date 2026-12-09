#include <cassert>
#include <cstdio>
#include <limits>
#include "query-kernel.cpp"
int main(){
 assert(qk_abi()==6&&qk_capacity()==10000);
 qk_lhs()[0]=1;qk_rhs()[0]=2;qk_kinds()[0]=1;
 qk_lhs()[1]=2;qk_rhs()[1]=2;qk_kinds()[1]=1;qk_kinds()[2]=0;
 assert(qk_filter(3,2)==1&&qk_index()[0]==0);assert(qk_filter(-1,0)==-1);
 qk_numbers()[0]=10;qk_numbers()[1]=-3;qk_numbers()[2]=5;
 assert(qk_aggregate(3)==0&&qk_result()[1]==12&&qk_result()[2]==4&&qk_result()[3]==-3&&qk_result()[4]==10);
 qk_sort_ranks()[0]=2;qk_sort_ranks()[1]=1;qk_sort_ranks()[2]=2;qk_sort_directions()[0]=1;
 assert(qk_sort(3,1)==3&&qk_index()[0]==1&&qk_index()[1]==0&&qk_index()[2]==2);
 qk_left_keys()[0]=1;qk_left_keys()[1]=0;qk_right_keys()[0]=1;qk_right_keys()[1]=1;
 qk_left_from()[0]=0;qk_left_to()[0]=100;qk_right_from()[0]=50;qk_right_to()[0]=150;qk_right_from()[1]=100;qk_right_to()[1]=200;
 assert(qk_join(2,2)==1&&qk_out_left()[0]==0&&qk_out_right()[0]==0&&qk_out_from()[0]==50&&qk_out_to()[0]==100);
 qk_left_to()[0]=std::numeric_limits<double>::infinity();assert(qk_join(2,2)==2);
 qk_truth_reset();assert(qk_truth_push(3,2)==0);assert(qk_truth_push(3,0)==0);assert(qk_truth_combine(3,1)==0);assert(qk_truth_finish(3)==2);
 qk_left_keys()[0]=1;qk_left_keys()[1]=1;qk_left_from()[0]=0;qk_left_to()[0]=100;qk_left_from()[1]=100;qk_left_to()[1]=200;
 assert(qk_coalesce(2)==1&&qk_out_to()[0]==200);
 qk_left_keys()[0]=1;qk_left_from()[0]=0;qk_left_to()[0]=100;qk_right_keys()[0]=1;qk_right_from()[0]=25;qk_right_to()[0]=75;
 assert(qk_coverage_join(1,1,1)==2&&qk_out_to()[0]==25&&qk_out_from()[1]==75);
 qk_left_keys()[0]=1;qk_right_keys()[0]=2;qk_left_from()[0]=0;qk_left_to()[0]=100;
 qk_left_keys()[1]=2;qk_right_keys()[1]=3;qk_left_from()[1]=50;qk_left_to()[1]=100;
 assert(qk_traverse(2,1,2,0,100)==2&&qk_path_length()[1]==3&&qk_path_nodes()[11]==3&&qk_out_from()[1]==50);
 qk_right_keys()[0]=1;qk_right_from()[0]=25;qk_right_to()[0]=75;
 assert(qk_build(1)==0&&qk_probe_start(1,0,100)==0&&qk_probe_next(1)==1&&qk_probe_work()==1);
 assert(qk_out_from()[0]==25&&qk_out_to()[0]==75&&qk_probe_next(0)==0);
 qk_left_keys()[0]=1;qk_left_keys()[1]=1;assert(qk_estimate_pairs(2,1)==2);
 qk_plan_counts()[0]=100;qk_plan_counts()[1]=1000;qk_plan_counts()[2]=1;
 qk_plan_x()[0]=0;qk_plan_y()[0]=1;qk_plan_rates()[0]=0.1;qk_plan_x()[1]=1;qk_plan_y()[1]=2;qk_plan_rates()[1]=0.001;
 assert(qk_plan(3,2)==3&&qk_plan_order()[2]==0);
 assert(qk_plan(3,1)==-2);
 qk_left_from()[0]=0;qk_left_to()[0]=10;qk_left_from()[1]=5;qk_left_to()[1]=15;
 qk_group_fns()[0]=1;qk_group_present()[0]=1;qk_group_present()[1]=1;qk_group_values()[0]=2;qk_group_values()[1]=4;
 assert(qk_group(2,1,100)==3&&qk_group_results()[0]==2&&qk_group_results()[1]==6&&qk_group_results()[2]==4);
 assert(qk_group(2,1,1)==-3);
 qk_group_fns()[0]=2;assert(qk_acc_reset(1)==0);qk_acc_present()[0]=1;qk_acc_input()[0]=2;assert(qk_acc_add()==0);qk_acc_input()[0]=4;assert(qk_acc_add()==0);assert(qk_acc_finish()==0&&qk_acc_output()[0]==3);
 qk_policy_action()[0]=1;qk_policy_table()[0]=2;qk_policy_subject()[0]=0;qk_policy_role()[0]=4;qk_policy_condition()[0]=1;qk_policy_actual()[0]=5;qk_policy_expected()[0]=5;qk_policy_roles()[0]=4;
 assert(qk_policy_match(1,1,2,3,7,7,1)==1&&qk_index()[0]==0);assert(qk_policy_match(1,1,2,3,7,8,1)==0);
 qk_policy_effect()[0]=1;qk_policy_col_count()[0]=-1;qk_policy_effect()[1]=2;qk_policy_col_count()[1]=1;qk_policy_cols()[32]=8;
 qk_policy_fields()[0]=8;qk_policy_fields()[1]=9;assert(qk_policy_columns(2,2)==2&&qk_policy_decisions()[0]==3&&qk_policy_decisions()[1]==1);
 qk_left_from()[0]=0;qk_left_to()[0]=100;assert(qk_surgery(1,25,75)==1&&qk_index()[0]==3);
 qk_integrity_keys()[0]=1;qk_integrity_keys()[1]=1;qk_integrity_from()[0]=0;qk_integrity_to()[0]=50;qk_integrity_from()[1]=50;qk_integrity_to()[1]=100;
 assert(qk_integrity_unique(2,10)==0);qk_integrity_from()[1]=49;assert(qk_integrity_unique(2,10)==1);qk_integrity_from()[1]=50;
 qk_integrity_keys()[2]=1;qk_integrity_from()[2]=0;qk_integrity_to()[2]=100;assert(qk_integrity_fk(2,1,10)==0);
 qk_integrity_from()[1]=60;assert(qk_integrity_fk(2,1,10)==1);
 assert(qk_integrity_gaps(2,0,100,10)==1&&qk_integrity_gap_from()[0]==50&&qk_integrity_gap_to()[0]==60);
 puts("PASS: native C++ query kernel ABI, filter, aggregates, stable sort and temporal hash join");
}

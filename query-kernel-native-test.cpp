#include <cassert>
#include <cstdio>
#include <limits>
#include "query-kernel.cpp"
int main(){
 assert(qk_abi()==2&&qk_capacity()==10000);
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
 puts("PASS: native C++ query kernel ABI, filter, aggregates, stable sort and temporal hash join");
}

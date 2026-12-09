#include "analytics.hpp"
#include "composition.hpp"
#include <chrono>
#include <iostream>
using namespace raftdb::workflow;
int main(){
 Definition d{"branch","1","wait",{{"wait",{false,{{"done","end"}}}},{"end",{true,{}}}}};
 auto p=parallel("p","1",{d,d,d});
 const std::vector<std::string> events={"b2_done","b0_done","b1_done"};
 constexpr int n=100000;
 std::size_t done=0;auto start=std::chrono::steady_clock::now();
 for(int i=0;i<n;++i)done+=simulate(p,p.initial,events).terminal;
 auto stop=std::chrono::steady_clock::now();
 std::vector<Observation> rows;rows.reserve(n*2);
 for(int i=0;i<n;++i){auto id=std::to_string(i);rows.push_back({id,"","wait",1,100,2*i+1,false});rows.push_back({id,"wait","end",2,150,2*i+2,true});}
 auto t=std::chrono::steady_clock::now();auto metrics=mine(std::move(rows),2*n,200);auto end=std::chrono::steady_clock::now();
 if(done!=n||metrics.completed!=n)return 1;
 std::cout<<"simulations="<<n<<" ms="<<std::chrono::duration<double,std::milli>(stop-start).count()
 <<" mining_events="<<2*n<<" ms="<<std::chrono::duration<double,std::milli>(end-t).count()<<"\n";
}

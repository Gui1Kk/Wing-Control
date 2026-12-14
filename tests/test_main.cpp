#include "wing/common.hpp"
#include <iostream>
int run_profile_tests();
int run_engine_tests();
int main(){CoInitializeEx(nullptr,COINIT_MULTITHREADED);int failures=0;try{failures+=run_profile_tests();failures+=run_engine_tests();}catch(const std::exception&e){std::cerr<<"UNCAUGHT: "<<e.what()<<'\n';++failures;}CoUninitialize();std::cout<<"TOTAL FAILURES="<<failures<<'\n';return failures?1:0;}

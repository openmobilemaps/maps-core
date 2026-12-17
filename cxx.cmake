# common cmake helpers for C++. 
# Functions prefixed with openmobilemaps__ "namespace" to make stand as "this
# is our code" out at call site.

####
# openmobilemaps__target_default_compile_options(name)
#
# Set C++ standard version and basic Warning options
####
function(openmobilemaps__target_default_compile_options name)
  target_compile_features(${name} PUBLIC cxx_std_23)
  target_compile_options(${name} PRIVATE -Werror -Wunused -Wundef -Wno-reorder)
  # use more aggressive unity build batches (default is 8 files per batch)
  set_target_properties(${name} PROPERTIES UNITY_BUILD_BATCH_SIZE 32)
endfunction()

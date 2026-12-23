// SPDX-License-Identifier: GPL-3.0-only
// The operations that FUTO's models use outside XNNPACK. ExecuTorch normally generates this list with Python.
#include <executorch/runtime/kernel/kernel_includes.h>
#include <executorch/runtime/kernel/operator_registry.h>
#include <optional>
#include <tuple>

namespace torch::executor::native {
using Context = ::executorch::runtime::KernelRuntimeContext;
using ::executorch::aten::ArrayRef;
using ::executorch::aten::MemoryFormat;
using ::executorch::aten::Scalar;
using ::executorch::aten::ScalarType;
using ::executorch::aten::Tensor;
using ::executorch::aten::TensorList;
using Ints = ArrayRef<int64_t>;

// Defined in ExecuTorch's kernels/portable/cpu.
Tensor& log_softmax_out(Context&, const Tensor&, int64_t, bool, Tensor&);
Tensor& arange_start_out(Context&, const Scalar&, const Scalar&, const Scalar&, Tensor&);
Tensor& atan2_out(Context&, const Tensor&, const Tensor&, Tensor&);
Tensor& bitwise_not_out(Context&, const Tensor&, Tensor&);
Tensor& clamp_out(Context&, const Tensor&, const std::optional<Scalar>&, const std::optional<Scalar>&, Tensor&);
Tensor& cumsum_out(Context&, const Tensor&, int64_t, std::optional<ScalarType>, Tensor&);
Tensor& embedding_out(Context&, const Tensor&, const Tensor&, int64_t, bool, bool, Tensor&);
Tensor& expand_copy_out(Context&, const Tensor&, Ints, bool, Tensor&);
Tensor& full_like_out(Context&, const Tensor&, const Scalar&, std::optional<MemoryFormat>, Tensor&);
Tensor& gt_scalar_out(Context&, const Tensor&, const Scalar&, Tensor&);
Tensor& lt_scalar_out(Context&, const Tensor&, const Scalar&, Tensor&);
std::tuple<Tensor&, Tensor&, Tensor&> native_layer_norm_out(Context&, const Tensor&, Ints, const std::optional<Tensor>&, const std::optional<Tensor>&, double, Tensor&, Tensor&, Tensor&);
Tensor& scalar_tensor_out(Context&, const Scalar&, Tensor&);
Tensor& select_copy_int_out(Context&, const Tensor&, int64_t, int64_t, Tensor&);
void split_with_sizes_copy_out(Context&, const Tensor&, Ints, int64_t, TensorList);
Tensor& squeeze_copy_dims_out(Context&, const Tensor&, Ints, Tensor&);
Tensor& sum_dim_out(Context&, const Tensor&, std::optional<Ints>, bool, std::optional<ScalarType>, Tensor&);
Tensor& unsqueeze_copy_out(Context&, const Tensor&, int64_t, Tensor&);
Tensor& where_out(Context&, const Tensor&, const Tensor&, const Tensor&, Tensor&);
Tensor& _to_dim_order_copy_out(Context&, const Tensor&, bool, std::optional<Ints>, Tensor&);

using ::executorch::runtime::EValue;
using ::executorch::runtime::Kernel;
using Values = ::executorch::runtime::Span<EValue*>;
#define OPERATION(name, call) Kernel(name, [](Context& c, Values v) { call; })

static const Kernel OPERATIONS[] = {
    OPERATION("aten::_log_softmax.out", log_softmax_out(c, v[0]->toTensor(), v[1]->toInt(), v[2]->toBool(), v[3]->toTensor())),
    OPERATION("aten::arange.start_out", arange_start_out(c, v[0]->toScalar(), v[1]->toScalar(), v[2]->toScalar(), v[3]->toTensor())),
    OPERATION("aten::atan2.out", atan2_out(c, v[0]->toTensor(), v[1]->toTensor(), v[2]->toTensor())),
    OPERATION("aten::bitwise_not.out", bitwise_not_out(c, v[0]->toTensor(), v[1]->toTensor())),
    OPERATION("aten::clamp.out", clamp_out(c, v[0]->toTensor(), v[1]->toOptional<Scalar>(), v[2]->toOptional<Scalar>(), v[3]->toTensor())),
    OPERATION("aten::cumsum.out", cumsum_out(c, v[0]->toTensor(), v[1]->toInt(), v[2]->toOptional<ScalarType>(), v[3]->toTensor())),
    OPERATION("aten::embedding.out", embedding_out(c, v[0]->toTensor(), v[1]->toTensor(), v[2]->toInt(), v[3]->toBool(), v[4]->toBool(), v[5]->toTensor())),
    OPERATION("aten::expand_copy.out", expand_copy_out(c, v[0]->toTensor(), v[1]->toIntList(), v[2]->toBool(), v[3]->toTensor())),
    OPERATION("aten::full_like.out", full_like_out(c, v[0]->toTensor(), v[1]->toScalar(), v[2]->toOptional<MemoryFormat>(), v[3]->toTensor())),
    OPERATION("aten::gt.Scalar_out", gt_scalar_out(c, v[0]->toTensor(), v[1]->toScalar(), v[2]->toTensor())),
    OPERATION("aten::lt.Scalar_out", lt_scalar_out(c, v[0]->toTensor(), v[1]->toScalar(), v[2]->toTensor())),
    OPERATION("aten::native_layer_norm.out", native_layer_norm_out(c, v[0]->toTensor(), v[1]->toIntList(), v[2]->toOptional<Tensor>(), v[3]->toOptional<Tensor>(),
                                                                   v[4]->toDouble(), v[5]->toTensor(), v[6]->toTensor(), v[7]->toTensor())),
    OPERATION("aten::scalar_tensor.out", scalar_tensor_out(c, v[0]->toScalar(), v[1]->toTensor())),
    OPERATION("aten::select_copy.int_out", select_copy_int_out(c, v[0]->toTensor(), v[1]->toInt(), v[2]->toInt(), v[3]->toTensor())),
    OPERATION("aten::split_with_sizes_copy.out", split_with_sizes_copy_out(c, v[0]->toTensor(), v[1]->toIntList(), v[2]->toInt(), v[3]->toTensorList())),
    OPERATION("aten::squeeze_copy.dims_out", squeeze_copy_dims_out(c, v[0]->toTensor(), v[1]->toIntList(), v[2]->toTensor())),
    OPERATION("aten::sum.IntList_out", sum_dim_out(c, v[0]->toTensor(), v[1]->toOptional<Ints>(), v[2]->toBool(), v[3]->toOptional<ScalarType>(), v[4]->toTensor())),
    OPERATION("aten::unsqueeze_copy.out", unsqueeze_copy_out(c, v[0]->toTensor(), v[1]->toInt(), v[2]->toTensor())),
    OPERATION("aten::where.self_out", where_out(c, v[0]->toTensor(), v[1]->toTensor(), v[2]->toTensor(), v[3]->toTensor())),
    OPERATION("dim_order_ops::_to_dim_order_copy.out", _to_dim_order_copy_out(c, v[0]->toTensor(), v[1]->toBool(), v[2]->toOptional<Ints>(), v[3]->toTensor())),
};
}  // namespace torch::executor::native

bool register_operations() {
    using namespace torch::executor::native;
    return ::executorch::runtime::register_kernels({OPERATIONS, std::size(OPERATIONS)}) == ::executorch::runtime::Error::Ok;
}

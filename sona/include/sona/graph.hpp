#pragma once

#include <optional>
#include "bitvm/proto/graphdef.hpp"

namespace sona
{

class GraphBuilder {
public:
    class Wire {
        friend class GraphBuilder;
        Wire (const GraphBuilder* owner, bitvm::proto::GraphInput input) :
            owner_ (owner), input_ (input) {}
        const GraphBuilder*      owner_;
        bitvm::proto::GraphInput input_;
    };
    explicit GraphBuilder (std::string name);
    GraphBuilder (const GraphBuilder&)            = delete;
    GraphBuilder& operator= (const GraphBuilder&) = delete;
    using Error                                   = bitvm::proto::GraphError;
    template <class T>
    using Result = std::expected<T, Error>;
    Result<Wire>              constant (float value);
    Result<Wire>              parameter (std::string name, float value);
    Result<std::vector<Wire>> unit (
        std::string                 type,
        bitvm::proto::Rate          rate,
        std::vector<Wire>           inputs,
        std::optional<std::uint8_t> outputs = {}
    );
    Result<bitvm::proto::GraphDef> finish () const;

private:
    bitvm::proto::GraphDef graph_;
};

}  // namespace sona

// CubismIdManager, built in place of the SDK's (NxLive2D.cmake leaves that one
// out). Its table is global and grows as models load while models on other
// threads look ids up, so lookups share a lock and a new id takes it alone.
// Ids are never removed and each lives at a fixed address, so a handle stays
// valid after the lock is let go.

#include "core/foundation/containers/string_map.h"
#include "core/foundation/threading/sync.h"

#include <Id/CubismId.hpp>
#include <Id/CubismIdManager.hpp>

namespace Live2D::Cubism::Framework {
namespace {

struct Index {
  nx::rw_lock lock;
  nx::string_map<CubismId *> ids;
};

Index &index() noexcept {
  static Index table;
  return table;
}

} // namespace

CubismIdManager::CubismIdManager() {}

CubismIdManager::~CubismIdManager() {
  {
    const nx::unique_lock<nx::rw_lock> held(index().lock);
    index().ids.clear();
  }
  for (csmUint32 i = 0; i < _ids.GetSize(); ++i)
    CSM_DELETE_SELF(CubismId, _ids[i]);
}

void CubismIdManager::RegisterIds(const csmChar **ids, const csmInt32 count) {
  for (csmInt32 i = 0; i < count; ++i)
    RegisterId(ids[i]);
}

void CubismIdManager::RegisterIds(const csmVector<csmString> &ids) {
  for (csmUint32 i = 0; i < ids.GetSize(); ++i)
    RegisterId(ids[i]);
}

const CubismId *CubismIdManager::GetId(const csmString &id) {
  return RegisterId(id.GetRawString());
}

const CubismId *CubismIdManager::GetId(const csmChar *id) {
  return RegisterId(id);
}

csmBool CubismIdManager::IsExist(const csmString &id) const {
  return IsExist(id.GetRawString());
}

csmBool CubismIdManager::IsExist(const csmChar *id) const {
  const nx::shared_lock<nx::rw_lock> held(index().lock);
  return FindId(id) != nullptr;
}

const CubismId *CubismIdManager::RegisterId(const csmChar *id) {
  {
    const nx::shared_lock<nx::rw_lock> held(index().lock);
    if (CubismId *const found = FindId(id))
      return found;
  }
  const nx::unique_lock<nx::rw_lock> held(index().lock);
  if (CubismId *const found = FindId(id))
    return found;
  CubismId *const made = CSM_NEW CubismId(id);
  _ids.PushBack(made);
  index().ids.emplace(nx::string(id), made);
  return made;
}

const CubismId *CubismIdManager::RegisterId(const csmString &id) {
  return RegisterId(id.GetRawString());
}

// Callers hold index().lock.
CubismId *CubismIdManager::FindId(const csmChar *id) const {
  const auto found = index().ids.find(nx::string_view(id));
  return found != index().ids.end() ? found->second : nullptr;
}

} // namespace Live2D::Cubism::Framework

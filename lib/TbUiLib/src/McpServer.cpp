/*
 Copyright (C) 2026 TrenchBroom contributors

 This file is part of TrenchBroom.

 TrenchBroom is free software: you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation, either version 3 of the License, or
 (at your option) any later version.

 TrenchBroom is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.

 You should have received a copy of the GNU General Public License
 along with TrenchBroom.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "ui/McpServer.h"

#include <QApplication>
#include <QBuffer>
#include <QDebug>
#include <QElapsedTimer>
#include <QFontMetricsF>
#include <QHttpServer>
#include <QHttpServerRequest>
#include <QHttpServerResponse>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QScopeGuard>
#include <QTcpServer>
#include <QUrl>

#include "base/NotifierConnection.h"
#include "base/PreferenceManager.h"
#include "gl/Material.h"
#include "gl/MaterialManager.h"
#include "gl/PerspectiveCamera.h"
#include "gl/ResourceManager.h"
#include "gl/Texture.h"
#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/CircleShape.h"
#include "mdl/EditorContext.h"
#include "mdl/EmptyPropertyValueValidator.h"
#include "mdl/Entity.h"
#include "mdl/EntityDefinition.h"
#include "mdl/EntityDefinitionManager.h"
#include "mdl/EntityNode.h"
#include "mdl/EntityNodeBase.h"
#include "mdl/EntityProperties.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/Group.h"
#include "mdl/GroupNode.h"
#include "mdl/Issue.h"
#include "mdl/Map.h"
#include "mdl/MapFormat.h"
#include "mdl/Map_Brushes.h"
#include "mdl/Map_Entities.h"
#include "mdl/Map_Geometry.h"
#include "mdl/Map_Groups.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/NodeContents.h"
#include "mdl/NodeQueries.h"
#include "mdl/NonIntegerVerticesValidator.h"
#include "mdl/PropertyDefinition.h"
#include "mdl/Selection.h"
#include "mdl/Transaction.h"
#include "mdl/UpdateBrushFaceAttributes.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "ui/AppController.h"
#include "ui/GetVersion.h"
#include "ui/MapDocument.h"
#include "ui/MapView3D.h"
#include "ui/MapWindow.h"
#include "ui/MapWindowManager.h"
#include "ui/QPathUtils.h"

#include "kd/result.h"

#include "vm/bbox.h"
#include "vm/scalar.h"
#include "vm/vec.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <exception>
#include <functional>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <unordered_map>
#include <variant>

namespace tb::ui
{
namespace
{

using Args = QJsonObject;
using StatusCode = QHttpServerResponse::StatusCode;

constexpr auto Instructions =
  "Edits the map open in the TrenchBroom level editor. +z is up. How large a map unit "
  "is differs between games: get_map_info reports the player's size from the game's "
  "player start, and the game may say more in worldspawnDescription, so scale "
  "steps, doorways, corridors and rooms to it. Keep "
  "coordinates on the grid.\n"
  "Before building, read the brush entity classes in get_map_info: games often need "
  "one to mark open space or volumes, and then rooms and doorways must be filled with "
  "it (build_voids and carve_opening take it as 'fill').\n"
  "Workflow: build rooms with build_voids by describing their air space (outdoor areas "
  "leave sides open), add stairs, "
  "arches and details with create_shape, cut doors with carve_opening, texture with "
  "set_face_materials, and check the result with render_view (exact labelled plans) "
  "and screenshot (which can look from anywhere without moving the user's view). "
  "To change existing rooms, stretch moves everything past a plane, so brushes "
  "crossing it, like walls, floors and fill, get longer or shorter: it makes rooms "
  "bigger or smaller and moves them with what's in them; move_opening moves a doorway "
  "along a wall, or the gap where a moved passage meets one. "
  "batch makes several calls one undo step. To edit brushes inside a room's group, "
  "select with 'inside' naming the group; while a group is open, everything created "
  "goes into it, so select with 'inside' \"\" when done.\n"
  "Edits report the problems they cause (overlapping brushes, entities stuck in "
  "brushes or each other, too little headroom for the player, editor issues); fix "
  "them before moving on. Notes, such as places the player has to crouch, are only "
  "for checking against the design. probe checks floors, ceilings and whether the player "
  "fits "
  "at given points; list_issues lists the editor's issues for the whole map.\n"
  "If the player can crouch, or to check walking with reach, the map needs heights the "
  "game doesn't tell the editor: when get_map_info's player lacks them, take them from "
  "the game's code or documentation or ask the user, and store them with set_player. "
  "reach then finds rooms the player can't get to, flying or walking.";

constexpr auto SupportedProtocolVersions = std::array{
  "2025-11-25",
  "2025-06-18",
};

QString qs(const std::string& str)
{
  return QString::fromStdString(str);
}

// Tool results

QJsonObject textResult(const QString& text, const bool isError = false)
{
  return {
    {"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", text}}}},
    {"isError", isError},
  };
}

QJsonObject errorResult(const QString& text)
{
  return textResult(text, true);
}

QJsonObject jsonResult(const QJsonObject& object)
{
  return textResult(
    QString::fromUtf8(QJsonDocument{object}.toJson(QJsonDocument::Compact)));
}

QJsonObject boolResult(const bool success, const QString& failureMessage)
{
  return success ? textResult("ok") : errorResult(failureMessage);
}

// Conversions

QJsonArray toJson(const vm::vec3d& v)
{
  return {v.x(), v.y(), v.z()};
}

QString pointText(const vm::vec3d& v)
{
  return QString{"[%1, %2, %3]"}.arg(v.x()).arg(v.y()).arg(v.z());
}

QString boundsText(const vm::bbox3d& bounds)
{
  return pointText(bounds.min) + "-" + pointText(bounds.max);
}

QJsonObject toJson(const vm::bbox3d& bounds)
{
  return {{"min", toJson(bounds.min)}, {"max", toJson(bounds.max)}};
}

std::optional<vm::vec3d> toVec3(const QJsonValue& value)
{
  const auto array = value.toArray();
  if (
    array.size() != 3 || !array[0].isDouble() || !array[1].isDouble()
    || !array[2].isDouble())
  {
    return std::nullopt;
  }
  return vm::vec3d{array[0].toDouble(), array[1].toDouble(), array[2].toDouble()};
}

std::optional<vm::bbox3d> toBBox(const QJsonValue& value)
{
  const auto min = toVec3(value["min"]);
  const auto max = toVec3(value["max"]);
  if (!min || !max)
  {
    return std::nullopt;
  }
  return vm::bbox3d{vm::min(*min, *max), vm::max(*min, *max)};
}

/** Reads the optional "within" filter. Returns false if it is present but malformed. */
bool readWithin(const Args& args, std::optional<vm::bbox3d>& within)
{
  if (!args.contains("within"))
  {
    return true;
  }
  within = toBBox(args["within"]);
  return within.has_value();
}

QJsonObject properties(const mdl::Entity& entity)
{
  auto result = QJsonObject{};
  for (const auto& property : entity.properties())
  {
    result[qs(property.key())] = qs(property.value());
  }
  return result;
}

QJsonObject selectionInfo(const mdl::Map& map)
{
  const auto& selection = map.selection();
  auto result = QJsonObject{
    {"groups", qsizetype(selection.groups.size())},
    {"entities", qsizetype(selection.entities.size())},
    {"brushes", qsizetype(selection.brushes.size())},
    {"patches", qsizetype(selection.patches.size())},
    {"faces", qsizetype(selection.brushFaces.size())},
  };
  if (const auto& bounds = map.selectionBounds())
  {
    result["bounds"] = toJson(*bounds);
  }
  return result;
}

std::vector<mdl::EntityNode*> allEntityNodes(mdl::Map& map)
{
  auto result = std::vector<mdl::EntityNode*>{};
  for (auto* node : mdl::collectDescendants(
         std::vector<mdl::Node*>{&map.worldNode()},
         [](const mdl::EntityNode&) { return true; }))
  {
    result.push_back(static_cast<mdl::EntityNode*>(node));
  }
  return result;
}

std::vector<mdl::BrushNode*> allBrushNodes(mdl::Map& map)
{
  auto result = std::vector<mdl::BrushNode*>{};
  for (auto* node : mdl::collectDescendants(
         std::vector<mdl::Node*>{&map.worldNode()},
         [](const mdl::BrushNode&) { return true; }))
  {
    result.push_back(static_cast<mdl::BrushNode*>(node));
  }
  return result;
}

MapView3D* view3D(MapWindow& window)
{
  return window.findChild<MapView3D*>();
}

/**
 * What the editor knows about the player: its size from the game's player start, and
 * the heights games don't tell the editor, which set_player stores in worldspawn so
 * that they travel with the map. Keys starting with _tb_ are the editor's own, and
 * games ignore them.
 */
struct PlayerMetrics
{
  std::optional<vm::vec3d> size;
  std::optional<double> crouch, step, jump;
};

constexpr auto PlayerKeys = std::array{
  std::pair{"crouchHeight", "_tb_mcp_crouch_height"},
  std::pair{"stepHeight", "_tb_mcp_step_height"},
  std::pair{"jumpHeight", "_tb_mcp_jump_height"},
};

std::optional<double> positiveProperty(const mdl::Entity& entity, const std::string& key)
{
  const auto* value = entity.property(key);
  auto ok = false;
  const auto number = value ? QString::fromStdString(*value).toDouble(&ok) : 0.0;
  return ok && number > 0 ? std::optional{number} : std::nullopt;
}

PlayerMetrics playerMetrics(mdl::Map& map)
{
  const auto* start = mdl::getPointEntityDefinition(
    map.entityDefinitionManager().definition("info_player_start"));
  const auto& world = map.worldNode().entity();
  return {
    start ? std::optional{vm::vec3d{start->bounds.size()}} : std::nullopt,
    positiveProperty(world, PlayerKeys[0].second),
    positiveProperty(world, PlayerKeys[1].second),
    positiveProperty(world, PlayerKeys[2].second),
  };
}

QJsonObject playerJson(const PlayerMetrics& player)
{
  auto result = QJsonObject{};
  if (player.size)
  {
    result["size"] = toJson(*player.size);
  }
  const auto heights = std::array{player.crouch, player.step, player.jump};
  for (size_t i = 0; i < heights.size(); ++i)
  {
    if (heights[i])
    {
      result[PlayerKeys[i].first] = *heights[i];
    }
  }
  return result;
}

/** The box the player takes up standing at 'feet', lifted off the floor it stands on. */
vm::bbox3d playerBox(const vm::vec3d& feet, const vm::vec3d& size, const double height)
{
  const auto half = vm::vec3d{size.x(), size.y(), 0} / 2.0;
  return {feet - half + vm::vec3d{0, 0, 0.01}, feet + half + vm::vec3d{0, 0, height}};
}

QJsonObject cameraInfo(const gl::Camera& camera)
{
  return {
    {"position", toJson(vm::vec3d{camera.position()})},
    {"direction", toJson(vm::vec3d{camera.direction()})},
  };
}

std::optional<vm::vec3d> transformationCenter(const mdl::Map& map, const Args& args)
{
  if (args.contains("center"))
  {
    return toVec3(args["center"]);
  }
  if (const auto bounds = mdl::transformationBounds(map))
  {
    return bounds->center();
  }
  return std::nullopt;
}

QJsonObject imageContent(const QImage& image)
{
  auto png = QByteArray{};
  auto buffer = QBuffer{&png};
  buffer.open(QIODevice::WriteOnly);
  image.save(&buffer, "PNG");
  return {
    {"type", "image"},
    {"data", QString::fromLatin1(png.toBase64())},
    {"mimeType", "image/png"},
  };
}

QJsonObject jsonContent(const QJsonObject& object)
{
  return {
    {"type", "text"},
    {"text", QString::fromUtf8(QJsonDocument{object}.toJson(QJsonDocument::Compact))},
  };
}

QString firstText(const QJsonObject& result)
{
  return result["content"][0]["text"].toString();
}

std::vector<mdl::GroupNode*> allGroupNodes(mdl::Map& map)
{
  auto result = std::vector<mdl::GroupNode*>{};
  for (auto* node : mdl::collectDescendants(
         std::vector<mdl::Node*>{&map.worldNode()},
         [](const mdl::GroupNode&) { return true; }))
  {
    result.push_back(static_cast<mdl::GroupNode*>(node));
  }
  return result;
}

/** World brushes, grouped or not: the map's structure, unlike brush entities. */
std::vector<mdl::BrushNode*> structuralBrushNodes(mdl::Map& map)
{
  auto result = allBrushNodes(map);
  std::erase_if(
    result, [&](const auto* node) { return node->entity() != &map.worldNode(); });
  return result;
}

/**
 * An id for a brush or entity, so that an agent can refer to one it listed. It stays the
 * same while the editor runs, also when the node is moved or changed, but a brush that
 * is cut or replaced becomes new brushes with new ids.
 */
qint64 nodeId(const mdl::Node& node)
{
  // ponytail: keyed by address; removed nodes live on in the undo stack, so an address
  // is only reused after the undo history drops a node, and then an old id could find
  // the new node
  static auto ids = std::unordered_map<const mdl::Node*, qint64>{};
  static auto next = qint64{1};
  const auto [it, added] = ids.try_emplace(&node, next);
  next += added ? 1 : 0;
  return it->second;
}

/** The brushes and entities in the map with the given ids. */
std::vector<mdl::Node*> nodesWithIds(mdl::Map& map, const std::set<qint64>& ids)
{
  auto result = std::vector<mdl::Node*>{};
  for (auto* node : allBrushNodes(map))
  {
    if (ids.contains(nodeId(*node)))
    {
      result.push_back(node);
    }
  }
  for (auto* node : allEntityNodes(map))
  {
    if (ids.contains(nodeId(*node)))
    {
      result.push_back(node);
    }
  }
  return result;
}

/** Describes where a brush lives, for error messages. */
QString describe(const mdl::Map& map, const mdl::BrushNode& node)
{
  const auto* entity = node.entity();
  const auto* group = node.containingGroup();
  const auto id = QString{" (id %1)"}.arg(nodeId(node));
  if (entity && entity != &map.worldNode())
  {
    return "a brush of " + qs(entity->entity().classname())
           + (group ? " in group '" + qs(group->group().name()) + "'" : QString{}) + id;
  }
  return (group ? "a brush of group '" + qs(group->group().name()) + "'"
                : QString{"a world brush"})
         + id;
}

/** Whether two boxes share some volume (touching is not enough). */
bool boxesOverlap(const vm::bbox3d& a, const vm::bbox3d& b)
{
  constexpr auto epsilon = 0.01;
  for (size_t i = 0; i < 3; ++i)
  {
    if (a.min[i] >= b.max[i] - epsilon || b.min[i] >= a.max[i] - epsilon)
    {
      return false;
    }
  }
  return true;
}

/**
 * The space an entity takes up: its model's when the model is loaded, since the class's
 * box doesn't turn with the entity and may only be a marker; its bounds otherwise.
 */
const vm::bbox3d& occupiedBounds(const mdl::EntityNode& node)
{
  return node.entity().modelFrame() ? node.modelBounds() : node.physicalBounds();
}

/**
 * The space an entity takes up, less up to a unit on each side: models often dip a
 * little into the floor or a wall they stand against, which isn't a problem.
 */
vm::bbox3d solidBounds(const mdl::EntityNode& node)
{
  const auto& bounds = occupiedBounds(node);
  const auto margin = vm::min(bounds.size() / 4.0, vm::vec3d{1, 1, 1});
  return vm::bbox3d{bounds.min + margin, bounds.max - margin};
}

bool hasVolume(const vm::bbox3d& box)
{
  return boxesOverlap(box, box);
}

mdl::BrushBuilder brushBuilder(const mdl::Map& map)
{
  const auto& config = map.gameInfo().gameConfig.faceAttribsConfig;
  return {
    map.worldNode().mapFormat(),
    map.worldBounds(),
    config.defaultUvAttributes,
    config.defaultSurfaceAttributes};
}

/** Unwraps a result, appending its error to 'errors' on failure. */
template <typename T>
std::optional<T> unwrap(Result<T> result, QStringList& errors)
{
  return std::move(result)
         | kdl::transform([](T value) { return std::optional{std::move(value)}; })
         | kdl::transform_error([&](const auto& e) {
             errors.append(qs(e.msg));
             return std::optional<T>{};
           })
         | kdl::value();
}

bool brushesOverlap(const mdl::Map& map, const mdl::Brush& a, const mdl::Brush& b)
{
  if (!boxesOverlap(a.bounds(), b.bounds()))
  {
    return false;
  }
  auto intersection = a;
  return (intersection.intersect(map.worldBounds(), b) | kdl::is_success())
         && hasVolume(intersection.bounds());
}

/** Subtracts the brushes that overlap 'brush' from it and returns what remains. */
std::vector<mdl::Brush> subtractBrushes(
  const mdl::Map& map,
  const mdl::Brush& brush,
  const std::vector<const mdl::Brush*>& subtrahends,
  const std::string& material,
  QStringList& errors)
{
  auto overlapping = std::vector<const mdl::Brush*>{};
  std::ranges::copy_if(subtrahends, std::back_inserter(overlapping), [&](const auto* s) {
    return boxesOverlap(brush.bounds(), s->bounds());
  });
  if (overlapping.empty())
  {
    return {brush};
  }

  auto result = std::vector<mdl::Brush>{};
  for (auto& fragment : brush.subtract(
         map.worldNode().mapFormat(), map.worldBounds(), material, overlapping))
  {
    if (auto b = unwrap(std::move(fragment), errors))
    {
      // a face where a cutter is flush with the brush gets the cutter's material, but
      // it is part of the brush's own face and keeps that face's look
      for (auto& face : b->faces())
      {
        if (const auto original = brush.findFace(face.boundary()))
        {
          face.copyAttributes(brush.face(*original));
        }
      }
      result.push_back(std::move(*b));
    }
  }
  return result;
}

/** Replaces each node with what remains after cutting the cutters out of it. */
void carveBrushes(
  mdl::Map& map,
  const std::vector<mdl::BrushNode*>& nodes,
  const std::vector<const mdl::Brush*>& cutters,
  const std::string& material,
  QStringList& errors)
{
  auto toAdd = kdl::flat_map<mdl::Node*, std::vector<std::unique_ptr<mdl::Node>>>{};
  auto toRemove = std::vector<mdl::Node*>{};
  for (auto* node : nodes)
  {
    for (auto& fragment : subtractBrushes(map, node->brush(), cutters, material, errors))
    {
      toAdd[node->parent()].push_back(
        std::make_unique<mdl::BrushNode>(std::move(fragment)));
    }
    toRemove.push_back(node);
  }
  mdl::addNodes(map, std::move(toAdd));
  mdl::removeNodes(map, toRemove);
}

// committing fails when the change can't be propagated to linked groups
const auto CommitError =
  QString{"The change could not be applied to the linked copies of a group"};

/** Adds brushes where new objects go and selects them. */
QJsonObject addBrushes(
  mdl::Map& map, std::vector<mdl::Brush> brushes, const std::string& commandName)
{
  auto nodes = std::vector<std::unique_ptr<mdl::Node>>{};
  for (auto& brush : brushes)
  {
    nodes.push_back(std::make_unique<mdl::BrushNode>(std::move(brush)));
  }

  auto transaction = mdl::Transaction{map, commandName};
  mdl::deselectAll(map);
  const auto added = mdl::addNodes(map, mdl::parentForNodes(map), std::move(nodes));
  if (added.empty())
  {
    transaction.cancel();
    return errorResult("Could not add brushes");
  }
  mdl::selectNodes(map, added);
  return transaction.commit() ? jsonResult(selectionInfo(map)) : errorResult(CommitError);
}

// Face materials: a material name for all faces, or names keyed by face direction

using FaceMaterials = std::map<QString, std::string>;

constexpr auto FaceKeys =
  std::array{"top", "bottom", "sides", "+x", "-x", "+y", "-y", "default"};

/** The direction key for a face; slopes up to 45 degrees count as top or bottom. */
QString faceKey(const vm::vec3d& normal)
{
  const auto x = std::abs(normal.x()), y = std::abs(normal.y()), z = std::abs(normal.z());
  if (z >= x && z >= y)
  {
    return normal.z() > 0 ? "top" : "bottom";
  }
  if (x >= y)
  {
    return normal.x() > 0 ? "+x" : "-x";
  }
  return normal.y() > 0 ? "+y" : "-y";
}

const std::string* materialFor(const FaceMaterials& materials, const vm::vec3d& normal)
{
  const auto key = faceKey(normal);
  const auto side = key.size() == 2 ? QString{"sides"} : key;
  for (const auto& candidate : {key, side, QString{"default"}})
  {
    if (const auto it = materials.find(candidate); it != materials.end())
    {
      return &it->second;
    }
  }
  return nullptr;
}

/**
 * Reads a material given as a name or as {direction: name}. 'fallback', if not empty,
 * applies to faces that no key matches.
 */
std::optional<FaceMaterials> readFaceMaterials(
  const QJsonValue& value, const std::string& fallback)
{
  auto result = FaceMaterials{};
  if (!fallback.empty())
  {
    result["default"] = fallback;
  }
  if (value.isUndefined() || value.isNull())
  {
    return result;
  }
  if (value.isString())
  {
    result["default"] = value.toString().toStdString();
    return result;
  }
  if (!value.isObject())
  {
    return std::nullopt;
  }
  const auto object = value.toObject();
  for (auto it = object.begin(); it != object.end(); ++it)
  {
    if (!it->isString() || !std::ranges::any_of(FaceKeys, [&](const char* key) {
          return it.key() == key;
        }))
    {
      return std::nullopt;
    }
    result[it.key()] = it->toString().toStdString();
  }
  return result;
}

std::string defaultMaterial(const FaceMaterials& materials)
{
  const auto it = materials.find("default");
  return it != materials.end() ? it->second : std::string{};
}

void applyFaceMaterials(mdl::Brush& brush, const FaceMaterials& materials)
{
  for (auto& face : brush.faces())
  {
    if (const auto* material = materialFor(materials, face.normal()))
    {
      face.setMaterialName(*material);
    }
  }
}

const auto MaterialError = QString{
  "'material' must be a material name or {top|bottom|sides|+x|-x|+y|-y|default: name}"};

std::optional<std::string> caulkMaterial(mdl::Map& map)
{
  for (const auto* material : map.materialManager().materials())
  {
    if (qs(material->name()).endsWith("caulk", Qt::CaseInsensitive))
    {
      return material->name();
    }
  }
  return std::nullopt;
}

// Void-first building

/**
 * The six wall pieces around a void. They butt together without overlapping: floor and
 * ceiling span the whole footprint, the y walls the full length between them and the x
 * walls fit in between.
 */
/** The sides of a room in the order shellBoxes builds them. */
constexpr auto ShellSides = std::array{"bottom", "top", "-y", "+y", "-x", "+x"};

/**
 * The floor, ceiling and walls around 'room', butt-joined, leaving out the sides marked
 * in 'open'. The other pieces then end at the room's edge on an open side instead of
 * jutting out past it.
 */
std::vector<vm::bbox3d> shellBoxes(
  const vm::bbox3d& room, const double t, const std::array<bool, 6>& open = {})
{
  const auto& a = room.min;
  const auto& b = room.max;
  const auto lo = vm::vec3d{
    open[4] ? a.x() : a.x() - t,
    open[2] ? a.y() : a.y() - t,
    open[0] ? a.z() : a.z() - t};
  const auto hi = vm::vec3d{
    open[5] ? b.x() : b.x() + t,
    open[3] ? b.y() : b.y() + t,
    open[1] ? b.z() : b.z() + t};
  const auto boxes = std::array{
    vm::bbox3d{{lo.x(), lo.y(), a.z() - t}, {hi.x(), hi.y(), a.z()}},
    vm::bbox3d{{lo.x(), lo.y(), b.z()}, {hi.x(), hi.y(), b.z() + t}},
    vm::bbox3d{{lo.x(), a.y() - t, a.z()}, {hi.x(), a.y(), b.z()}},
    vm::bbox3d{{lo.x(), b.y(), a.z()}, {hi.x(), b.y() + t, b.z()}},
    vm::bbox3d{{a.x() - t, a.y(), a.z()}, {a.x(), b.y(), b.z()}},
    vm::bbox3d{{b.x(), a.y(), a.z()}, {b.x() + t, b.y(), b.z()}},
  };
  auto result = std::vector<vm::bbox3d>{};
  for (size_t i = 0; i < boxes.size(); ++i)
  {
    if (!open[i])
    {
      result.push_back(boxes[i]);
    }
  }
  return result;
}

/**
 * Whether walls surround 'point' on all six sides, as they do inside a room. Looking
 * along each axis both ways, some wall must cover the point's other two coordinates.
 */
bool enclosed(const vm::vec3d& point, const std::vector<vm::bbox3d>& walls)
{
  for (size_t axis = 0; axis < 3; ++axis)
  {
    for (const auto ahead : {true, false})
    {
      if (!std::ranges::any_of(walls, [&](const auto& wall) {
            for (size_t other = 0; other < 3; ++other)
            {
              if (
                other != axis
                && (point[other] < wall.min[other] || point[other] > wall.max[other]))
              {
                return false;
              }
            }
            return ahead ? wall.min[axis] >= point[axis] : wall.max[axis] <= point[axis];
          }))
      {
        return false;
      }
    }
  }
  return true;
}

/** Points the camera from 'position' (default: where it is) at 'target', if given. */
std::optional<QString> aimCamera(gl::Camera& camera, const Args& args)
{
  const auto position = args.contains("position")
                          ? toVec3(args["position"])
                          : std::optional{vm::vec3d{camera.position()}};
  const auto target = args.contains("target") ? toVec3(args["target"]) : std::nullopt;
  if (!position || (args.contains("target") && !target))
  {
    return "'position' and 'target' must be [x,y,z]";
  }
  if (target && vm::squared_length(*target - *position) == 0.0)
  {
    return "'target' must differ from the camera position";
  }

  camera.moveTo(vm::vec3f{*position});
  if (target)
  {
    // looking straight up or down needs a different up vector
    const auto direction = vm::normalize(*target - *position);
    const auto up =
      std::abs(direction.z()) > 0.99 ? vm::vec3f{0, 1, 0} : vm::vec3f{0, 0, 1};
    camera.lookAt(vm::vec3f{*target}, up);
  }
  return std::nullopt;
}

// Filling: some games mark open space or volumes with a brush entity

struct Fill
{
  const mdl::EntityDefinition* definition = nullptr;
  std::string material;
};

/** Reads 'fill'; false if it is given but names no brush entity of the game. */
bool readFill(mdl::Map& map, const Args& args, Fill& fill)
{
  if (!args.contains("fill"))
  {
    return true;
  }
  fill.definition = map.entityDefinitionManager().definition(
    args["fill"]["classname"].toString().toStdString());
  fill.material =
    args["fill"]["material"].toString(qs(map.currentMaterialName())).toStdString();
  return fill.definition
         && fill.definition->name != mdl::EntityPropertyValues::WorldspawnClassname
         && mdl::getType(*fill.definition) == mdl::EntityDefinitionType::Brush;
}

const auto FillError =
  QString{"'fill' needs the classname of a brush entity the game defines"};

/** Fills a box with a brush entity of the fill's class; nullptr if that fails. */
mdl::Node* addFill(mdl::Map& map, const vm::bbox3d& bounds, const Fill& fill)
{
  auto errors = QStringList{};
  auto brush = unwrap(brushBuilder(map).createCuboid(bounds, fill.material), errors);
  auto* node = brush ? mdl::addNode(
                         map,
                         mdl::parentForNodes(map),
                         std::make_unique<mdl::BrushNode>(std::move(*brush)))
                     : nullptr;
  if (!node)
  {
    return nullptr;
  }
  mdl::deselectAll(map);
  mdl::selectNodes(map, {node});
  auto* entity = mdl::createBrushEntity(map, *fill.definition);
  mdl::deselectAll(map);
  return entity;
}

struct RoomMaterials
{
  std::string floor, ceiling, walls, outside;
};

/**
 * The material a face gets: an inner material if any of it faces into one of the voids,
 * such as the wall of an earlier room that a new room reuses for part of its length.
 */
/** The face's bounds, moved off the face and given some thickness along its normal. */
vm::bbox3d faceFront(const mdl::BrushFace& face)
{
  const auto vertices = face.vertexPositions();
  const auto bounds = vm::bbox3d::merge_all(vertices.begin(), vertices.end());
  const auto offset = face.normal() * 0.5;
  const auto thickness = vm::abs(face.normal()) * 0.25;
  return vm::bbox3d{bounds.min + offset - thickness, bounds.max + offset + thickness};
}

const std::string& roomMaterialFor(
  const mdl::BrushFace& face,
  const std::vector<vm::bbox3d>& voids,
  const RoomMaterials& materials)
{
  const auto front = faceFront(face);
  if (!std::ranges::any_of(voids, [&](const auto& v) { return boxesOverlap(front, v); }))
  {
    return materials.outside;
  }
  return face.normal().z() > 0.7    ? materials.floor
         : face.normal().z() < -0.7 ? materials.ceiling
                                    : materials.walls;
}

// Orthographic plan views

struct ViewSpec
{
  const char* name;
  size_t u, v, depth;
  double nearSign;
  const char* right;
  const char* up;
};

constexpr auto Views = std::array{
  ViewSpec{"top", 0, 1, 2, 1.0, "+x", "+y"},
  ViewSpec{"front", 0, 2, 1, -1.0, "+x", "+z"},
  ViewSpec{"side", 1, 2, 0, 1.0, "+y", "+z"},
};

/** Andrew's monotone chain. */
QPolygonF convexHull(std::vector<QPointF> points)
{
  std::ranges::sort(points, [](const auto& a, const auto& b) {
    return a.x() < b.x() || (a.x() == b.x() && a.y() < b.y());
  });
  if (points.size() < 3)
  {
    return QPolygonF{QList<QPointF>{points.begin(), points.end()}};
  }
  const auto cross = [](const QPointF& o, const QPointF& a, const QPointF& b) {
    return (a.x() - o.x()) * (b.y() - o.y()) - (a.y() - o.y()) * (b.x() - o.x());
  };
  auto hull = std::vector<QPointF>(2 * points.size());
  auto k = size_t{0};
  for (const auto& p : points)
  {
    while (k >= 2 && cross(hull[k - 2], hull[k - 1], p) <= 0)
    {
      --k;
    }
    hull[k++] = p;
  }
  for (auto i = points.size() - 1, lower = k + 1; i-- > 0;)
  {
    while (k >= lower && cross(hull[k - 2], hull[k - 1], points[i]) <= 0)
    {
      --k;
    }
    hull[k++] = points[i];
  }
  hull.resize(k - 1);
  return QPolygonF{QList<QPointF>{hull.begin(), hull.end()}};
}

void drawHaloText(QPainter& painter, const QPointF& center, const QString& text)
{
  const auto metrics = QFontMetricsF{painter.font()};
  auto path = QPainterPath{};
  path.addText(
    center - QPointF{metrics.horizontalAdvance(text) / 2, -metrics.ascent() / 3},
    painter.font(),
    text);
  painter.strokePath(path, QPen{Qt::white, 3});
  painter.fillPath(path, Qt::black);
}

QJsonObject renderView(
  mdl::Map& map, const ViewSpec& view, std::optional<vm::bbox3d> region, const int size)
{
  const auto brushes = allBrushNodes(map);
  auto pointEntities = std::vector<mdl::EntityNode*>{};
  std::ranges::copy_if(
    allEntityNodes(map), std::back_inserter(pointEntities), [](const auto* node) {
      return !node->hasChildren();
    });
  const auto inRegion = [&](const vm::bbox3d& bounds) {
    return !region || boxesOverlap(*region, bounds);
  };

  auto frame = region;
  if (!frame)
  {
    for (const auto* node : brushes)
    {
      frame = frame ? vm::merge(*frame, node->logicalBounds()) : node->logicalBounds();
    }
    for (const auto* node : pointEntities)
    {
      frame = frame ? vm::merge(*frame, node->logicalBounds()) : node->logicalBounds();
    }
    frame = frame ? frame->expand(32) : vm::bbox3d{256};
  }
  // nothing lies outside the world, and the grid needs coordinates it can step through
  const auto lo = vm::max(frame->min, map.worldBounds().min);
  const auto hi = vm::min(frame->max, map.worldBounds().max);

  const auto u = view.u, v = view.v;
  const auto extentU = hi[u] - lo[u];
  const auto extentV = hi[v] - lo[v];
  if (extentU <= 0 || extentV <= 0 || hi[view.depth] < lo[view.depth])
  {
    return errorResult("'region' is flat in this view or outside the world");
  }
  frame = vm::bbox3d{lo, hi};

  constexpr auto pad = 48.0;
  const auto scale = (size - 2 * pad) / std::max(extentU, extentV);
  auto image = QImage{
    int(std::ceil(extentU * scale + 2 * pad)),
    int(std::ceil(extentV * scale + 2 * pad)),
    QImage::Format_RGB32};
  image.fill(Qt::white);
  const auto toPixel = [&](const vm::vec3d& p) {
    return QPointF{
      pad + (p[u] - frame->min[u]) * scale, pad + (frame->max[v] - p[v]) * scale};
  };

  auto painter = QPainter{&image};
  painter.setRenderHint(QPainter::Antialiasing);
  auto font = painter.font();
  font.setPixelSize(11);
  painter.setFont(font);

  // grid, labelled along the top and left margins
  auto step = 1.0;
  while (step * scale < 16)
  {
    step *= 2;
  }
  auto labelStep = step;
  while (labelStep * scale < 48)
  {
    labelStep *= 2;
  }
  const auto area = QRectF{pad, pad, extentU * scale, extentV * scale};
  for (const auto axis : {u, v})
  {
    for (auto w = std::ceil(frame->min[axis] / step) * step; w <= frame->max[axis];
         w += step)
    {
      const auto labelled = std::fmod(w, labelStep) == 0;
      painter.setPen(
        w == 0     ? QColor{150, 150, 150}
        : labelled ? QColor{210, 210, 210}
                   : QColor{235, 235, 235});
      auto point = frame->min;
      point[axis] = w;
      const auto p = toPixel(point);
      if (axis == u)
      {
        painter.drawLine(QPointF{p.x(), area.top()}, QPointF{p.x(), area.bottom()});
      }
      else
      {
        painter.drawLine(QPointF{area.left(), p.y()}, QPointF{area.right(), p.y()});
      }
      if (labelled)
      {
        painter.setPen(Qt::darkGray);
        const auto label = QString::number(w);
        if (axis == u)
        {
          painter.drawText(QRectF{p.x() - 30, pad - 18, 60, 14}, Qt::AlignCenter, label);
        }
        else
        {
          painter.drawText(
            QRectF{0, p.y() - 7, pad - 4, 14}, Qt::AlignRight | Qt::AlignVCenter, label);
        }
      }
    }
  }

  painter.setClipRect(area);

  // brushes, far to near
  auto visible = std::vector<mdl::BrushNode*>{};
  std::ranges::copy_if(brushes, std::back_inserter(visible), [&](const auto* node) {
    return inRegion(node->logicalBounds());
  });
  std::ranges::sort(visible, [&](const auto* a, const auto* b) {
    return view.nearSign * a->logicalBounds().center()[view.depth]
           < view.nearSign * b->logicalBounds().center()[view.depth];
  });
  for (const auto* node : visible)
  {
    auto points = std::vector<QPointF>{};
    for (const auto& position : node->brush().vertexPositions())
    {
      points.push_back(toPixel(position));
    }
    const auto* entity = node->entity();
    const auto color = node->selected()                       ? QColor{230, 120, 0}
                       : entity && entity != &map.worldNode() ? QColor{40, 90, 200}
                                                              : QColor{40, 40, 40};
    auto fill = color;
    fill.setAlpha(28);
    painter.setPen(QPen{color, node->selected() ? 2.0 : 1.0});
    painter.setBrush(fill);
    painter.drawPolygon(convexHull(std::move(points)));
  }

  // point entities
  painter.setBrush(QColor{30, 160, 60, 60});
  for (const auto* node : pointEntities)
  {
    const auto& bounds = occupiedBounds(*node);
    if (!inRegion(bounds))
    {
      continue;
    }
    const auto rect = QRectF{toPixel(bounds.min), toPixel(bounds.max)}.normalized();
    painter.setPen(
      QPen{node->selected() ? QColor{230, 120, 0} : QColor{30, 130, 50}, 1.5});
    painter.drawRect(rect);
    painter.setPen(QColor{30, 110, 40});
    painter.drawText(rect.bottomLeft() + QPointF{0, 12}, qs(node->entity().classname()));
  }

  // group names
  font.setBold(true);
  font.setPixelSize(13);
  painter.setFont(font);
  const auto metrics = QFontMetricsF{font};
  auto labels = std::vector<QRectF>{};
  for (const auto* group : allGroupNodes(map))
  {
    if (inRegion(group->logicalBounds()))
    {
      const auto name = qs(group->group().name());
      auto center = toPixel(group->logicalBounds().center());
      const auto box = [&] {
        const auto width = metrics.horizontalAdvance(name);
        return QRectF{
          center.x() - width / 2,
          center.y() - metrics.height() / 2,
          width,
          metrics.height()};
      };
      while (std::ranges::any_of(
        labels, [&](const auto& label) { return label.intersects(box()); }))
      {
        center.ry() += metrics.height();
      }
      labels.push_back(box());
      drawHaloText(painter, center, name);
    }
  }

  painter.setClipping(false);
  painter.setPen(Qt::black);
  painter.drawText(
    QPointF{4, 14},
    QString{"%1 view - right %2, up %3 - grid %4"}
      .arg(view.name)
      .arg(view.right)
      .arg(view.up)
      .arg(step));
  painter.end();

  const auto axisName = [](const size_t axis) { return QString{"xyz"[axis]}; };
  return QJsonObject{
    {"content",
     QJsonArray{
       imageContent(image),
       jsonContent({
         {"view", view.name},
         {"right", view.right},
         {"up", view.up},
         {"grid", step},
         {"region", toJson(*frame)},
         {"pixelToWorld",
          QString{"%1 = %2 + (px - %3) / %4, %5 = %6 - (py - %3) / %4"}
            .arg(axisName(u))
            .arg(frame->min[u])
            .arg(pad)
            .arg(scale)
            .arg(axisName(v))
            .arg(frame->max[v])},
       }),
     }},
  };
}

QJsonObject entityDefinitionDetails(const mdl::EntityDefinition& definition)
{
  static constexpr auto typeNames = std::array{
    "link_target",
    "link_source",
    "string",
    "boolean",
    "integer",
    "float",
    "choice",
    "flags",
    "origin",
    "input",
    "output",
    "color",
    "color",
    "color",
    "unknown",
  };
  static_assert(typeNames.size() == std::variant_size_v<mdl::PropertyValueType>);

  auto properties = QJsonArray{};
  for (const auto& property : definition.propertyDefinitions)
  {
    auto entry = QJsonObject{
      {"key", qs(property.key)},
      {"type", typeNames[property.valueType.index()]},
    };
    if (!property.shortDescription.empty())
    {
      entry["description"] = qs(property.shortDescription);
    }
    if (const auto value = mdl::PropertyDefinition::defaultValue(property))
    {
      entry["default"] = qs(*value);
    }
    if (
      const auto* choice =
        std::get_if<mdl::PropertyValueTypes::Choice>(&property.valueType))
    {
      auto options = QJsonArray{};
      for (const auto& option : choice->options)
      {
        options.append(QJsonObject{
          {"value", qs(option.value)}, {"description", qs(option.description)}});
      }
      entry["options"] = options;
    }
    if (
      const auto* flags =
        std::get_if<mdl::PropertyValueTypes::Flags>(&property.valueType))
    {
      auto values = QJsonArray{};
      for (const auto& flag : flags->flags)
      {
        values.append(
          QJsonObject{{"value", flag.value}, {"description", qs(flag.shortDescription)}});
      }
      entry["flags"] = values;
    }
    properties.append(entry);
  }

  auto result = QJsonObject{
    {"classname", qs(definition.name)},
    {"type",
     mdl::getType(definition) == mdl::EntityDefinitionType::Point ? "point" : "brush"},
    {"description", qs(definition.description)},
    {"properties", properties},
  };
  if (const auto* point = mdl::getPointEntityDefinition(&definition))
  {
    result["bounds"] = toJson(point->bounds);
  }
  return result;
}

// Problem reports: what an edit broke, checked on the nodes it added or changed

std::vector<mdl::EntityNode*> pointEntityNodes(mdl::Map& map)
{
  auto result = std::vector<mdl::EntityNode*>{};
  for (auto* node : mdl::collectDescendants(
         std::vector<mdl::Node*>{&map.worldNode()},
         [](const mdl::EntityNode& node) { return node.entity().pointEntity(); }))
  {
    result.push_back(static_cast<mdl::EntityNode*>(node));
  }
  return result;
}

QString describe(const mdl::EntityNode& node)
{
  return qs(node.entity().classname()) + QString{" (id %1)"}.arg(nodeId(node)) + " at "
         + pointText(node.entity().origin());
}

QString describe(const mdl::Map& map, const mdl::Node& node)
{
  if (const auto* brush = dynamic_cast<const mdl::BrushNode*>(&node))
  {
    return describe(map, *brush);
  }
  if (const auto* entity = dynamic_cast<const mdl::EntityNode*>(&node))
  {
    return describe(*entity);
  }
  if (const auto* group = dynamic_cast<const mdl::GroupNode*>(&node))
  {
    return "group '" + qs(group->group().name()) + "'";
  }
  return qs(node.name());
}

/** Whether a brush and a box share some volume (touching is not enough). */
bool brushOverlapsBox(mdl::Map& map, const mdl::Brush& brush, const vm::bbox3d& box)
{
  if (!boxesOverlap(brush.bounds(), box))
  {
    return false;
  }
  auto errors = QStringList{};
  const auto boxBrush = unwrap(brushBuilder(map).createCuboid(box, ""), errors);
  return boxBrush && brushesOverlap(map, brush, *boxBrush);
}

/** The distance from a point to the nearest world brush surface in a direction. */
std::optional<double> distanceToBrush(
  mdl::Map& map, const vm::vec3d& point, const vm::vec3d& direction)
{
  auto nearest = std::optional<double>{};
  const auto ray = vm::ray3d{point, direction};
  for (const auto* node : structuralBrushNodes(map))
  {
    for (const auto& face : node->brush().faces())
    {
      if (const auto distance = face.intersectWithRay(ray))
      {
        nearest = nearest ? std::min(*nearest, *distance) : *distance;
      }
    }
  }
  return nearest;
}

/**
 * Opens the group named 'name', closing open groups that don't contain it and opening
 * the ones around it, since groups open one level at a time. An empty name closes all.
 */
std::optional<QString> enterGroup(mdl::Map& map, const QString& name)
{
  auto* target = static_cast<mdl::GroupNode*>(nullptr);
  if (!name.isEmpty())
  {
    auto matches = std::vector<mdl::GroupNode*>{};
    std::ranges::copy_if(
      allGroupNodes(map), std::back_inserter(matches), [&](const auto* group) {
        return qs(group->group().name()) == name;
      });
    if (matches.empty())
    {
      return "No group named '" + name + "'";
    }
    if (matches.size() > 1)
    {
      return QString{"%1 groups are named '%2'; rename one"}
        .arg(matches.size())
        .arg(name);
    }
    target = matches.front();
  }
  auto path = std::vector<mdl::GroupNode*>{};
  for (auto* group = target; group; group = group->containingGroup())
  {
    path.insert(path.begin(), group);
  }
  while (map.editorContext().currentGroup()
         && std::ranges::find(path, map.editorContext().currentGroup()) == path.end())
  {
    mdl::closeGroup(map);
  }
  auto next = std::ranges::find(path, map.editorContext().currentGroup());
  for (next = next == path.end() ? path.begin() : next + 1; next != path.end(); ++next)
  {
    mdl::openGroup(map, **next);
  }
  return std::nullopt;
}

bool insideBrush(mdl::Map& map, const vm::vec3d& point)
{
  return std::ranges::any_of(structuralBrushNodes(map), [&](const auto* node) {
    return node->logicalBounds().contains(point) && node->brush().containsPoint(point);
  });
}

/**
 * Finds what the changed nodes broke: world brushes overlapping each other, point
 * entities stuck in brushes or in each other, walkable surfaces with less headroom
 * than the player is tall, and the editor's own issues.
 */
struct Problem
{
  /** What the problem is about: two nodes (the same one twice if only one) and a detail
   * such as an issue type, so that it can be recognised after the nodes moved. */
  std::tuple<const void*, const void*, int> key;
  QString text;
  /** Worth knowing but not wrong, such as a place the player has to crouch. */
  bool note = false;
};

std::vector<Problem> findProblems(mdl::Map& map, const std::vector<mdl::Node*>& changed)
{
  auto problems = std::vector<Problem>{};
  auto brushes = std::vector<const mdl::BrushNode*>{};
  auto entities = std::vector<const mdl::EntityNode*>{};
  for (const auto* node : changed)
  {
    if (const auto* brush = dynamic_cast<const mdl::BrushNode*>(node);
        brush && brush->entity() == &map.worldNode())
    {
      brushes.push_back(brush);
    }
    else if (const auto* entity = dynamic_cast<const mdl::EntityNode*>(node);
             entity && entity->entity().pointEntity())
    {
      entities.push_back(entity);
    }
  }

  auto reported = std::set<std::tuple<const void*, const void*, int>>{};
  const auto report = [&](
                        const void* a,
                        const void* b,
                        const int detail,
                        const QString& problem,
                        const bool note = false) {
    const auto [first, second] = std::minmax(a, b);
    const auto key = std::tuple{first, second, detail};
    if (reported.insert(key).second)
    {
      problems.push_back({key, problem, note});
    }
  };
  const auto stuck = [&](const mdl::EntityNode& entity, const mdl::BrushNode& brush) {
    report(
      &brush,
      &entity,
      0,
      describe(entity) + " is stuck in " + describe(map, brush) + " at "
        + boundsText(brush.logicalBounds()));
  };

  const auto world = structuralBrushNodes(map);
  const auto points = pointEntityNodes(map);
  for (const auto* brush : brushes)
  {
    for (const auto* other : world)
    {
      if (other != brush && brushesOverlap(map, brush->brush(), other->brush()))
      {
        report(
          brush,
          other,
          0,
          describe(map, *brush) + " at " + boundsText(brush->logicalBounds())
            + " overlaps " + describe(map, *other) + " at "
            + boundsText(other->logicalBounds()));
      }
    }
    for (const auto* entity : points)
    {
      if (brushOverlapsBox(map, brush->brush(), solidBounds(*entity)))
      {
        stuck(*entity, *brush);
      }
    }
  }
  for (const auto* entity : entities)
  {
    for (const auto* brush : world)
    {
      if (brushOverlapsBox(map, brush->brush(), solidBounds(*entity)))
      {
        stuck(*entity, *brush);
      }
    }
    for (const auto* other : points)
    {
      if (other != entity && boxesOverlap(solidBounds(*entity), solidBounds(*other)))
      {
        report(entity, other, 0, describe(*entity) + " overlaps " + describe(*other));
      }
    }
  }

  // ponytail: headroom is measured above the centre of each walkable face only
  if (const auto player = playerMetrics(map); player.size)
  {
    // a player that crouches only needs room to crouch, but should hear where it must
    const auto standing = player.size->z();
    const auto height = player.crouch.value_or(standing);
    // Faces narrower than this, such as the facets of a pipe, are too small to stand
    // on; a quarter of the player's width still leaves the treads of steep stairs.
    const auto narrowest = std::min(player.size->x(), player.size->y()) / 4;
    for (const auto* brush : brushes)
    {
      const auto& faces = brush->brush().faces();
      for (size_t i = 0; i < faces.size(); ++i)
      {
        const auto& face = faces[i];
        const auto start = face.center() + vm::vec3d{0, 0, 0.01};
        const auto vertices = face.vertexPositions();
        const auto extent =
          vm::bbox3d::merge_all(vertices.begin(), vertices.end()).size();
        if (
          face.normal().z() < 0.7 || std::min(extent.x(), extent.y()) < narrowest
          || insideBrush(map, start))
        {
          continue;
        }
        const auto room = distanceToBrush(map, start, vm::vec3d{0, 0, 1});
        if (room && *room + 0.01 >= height && *room + 0.01 < standing)
        {
          report(
            brush,
            brush,
            -1 - int(i),
            QString{"The player has to crouch above %1: %2 units of headroom (it is %3 "
                    "tall, %4 crouched)"}
              .arg(pointText(face.center()))
              .arg(*room + 0.01)
              .arg(standing)
              .arg(height),
            true);
        }
        else if (room && *room + 0.01 < height)
        {
          report(
            brush,
            brush,
            -1 - int(i),
            QString{"Only %1 units of headroom above %2 (the player is %3 tall%4)"}
              .arg(*room + 0.01)
              .arg(pointText(face.center()))
              .arg(player.size->z())
              .arg(player.crouch ? QString{", %1 crouched"}.arg(*player.crouch) : ""));
        }
      }
    }
  }

  // Some issues aren't worth fixing and would only invite agents to make things up or
  // give up on a design: empty values usually come from a class's defaults and are
  // meant to stay empty, and round shapes can't have integer vertices. list_issues
  // still lists them. Nodes cache their issues for the validators first asked, so all
  // of them are asked and the issues filtered here.
  const auto validators = map.worldNode().registeredValidators();
  auto ignored = std::set<mdl::IssueType>{};
  for (const auto* validator : validators)
  {
    if (
      dynamic_cast<const mdl::EmptyPropertyValueValidator*>(validator)
      || dynamic_cast<const mdl::NonIntegerVerticesValidator*>(validator))
    {
      ignored.insert(validator->type());
    }
  }
  for (auto* node : changed)
  {
    for (const auto* issue : node->issues(validators))
    {
      if (!issue->hidden() && !ignored.contains(issue->type()))
      {
        report(
          node,
          node,
          issue->type(),
          describe(map, *node) + ": " + qs(issue->description()));
      }
    }
  }
  return problems;
}

/** Collects the nodes that are added or changed while it exists. */
class ChangedNodes
{
public:
  explicit ChangedNodes(mdl::Map& map)
  {
    const auto add = [this](const std::vector<mdl::Node*>& nodes) {
      m_nodes.insert(nodes.begin(), nodes.end());
    };
    m_connections.push_back(
      map.nodesWereAddedNotifier.connect([this](const std::vector<mdl::Node*>& nodes) {
        m_nodes.insert(nodes.begin(), nodes.end());
        m_added.insert(nodes.begin(), nodes.end());
      }));
    // the problems that nodes had before this call first changed them aren't its doing
    m_connections.push_back(map.nodesWillChangeNotifier.connect(
      [this, &map](const std::vector<mdl::Node*>& nodes) {
        auto all = mdl::collectDescendants(nodes);
        all.insert(all.end(), nodes.begin(), nodes.end());
        auto unseen = std::vector<mdl::Node*>{};
        for (auto* node : all)
        {
          if (!m_added.contains(node) && m_seen.insert(node).second)
          {
            unseen.push_back(node);
          }
        }
        for (const auto& problem : findProblems(map, unseen))
        {
          m_earlierProblems.insert(problem.key);
        }
      }));
    m_connections.push_back(map.nodesDidChangeNotifier.connect(add));
    m_connections.push_back(
      map.nodesWereRemovedNotifier.connect([&](const std::vector<mdl::Node*>& nodes) {
        for (auto* node : nodes)
        {
          m_nodes.erase(node);
        }
      }));
  }

  /** The changed nodes that are still in the map, with their descendants. */
  std::vector<mdl::Node*> nodes(const mdl::Map& map) const
  {
    auto inMap = std::vector<mdl::Node*>{};
    for (auto* node : m_nodes)
    {
      const auto* root = node;
      while (root->parent())
      {
        root = root->parent();
      }
      if (root == &map.worldNode())
      {
        inMap.push_back(node);
      }
    }
    auto result = mdl::collectDescendants(inMap);
    result.insert(result.end(), inMap.begin(), inMap.end());
    return kdl::vec_sort_and_remove_duplicates(std::move(result));
  }

  /** The problems and notes of the changed nodes that they didn't have before. */
  std::pair<QStringList, QStringList> newProblems(mdl::Map& map) const
  {
    auto problems = QStringList{};
    auto notes = QStringList{};
    for (const auto& problem : findProblems(map, nodes(map)))
    {
      if (!m_earlierProblems.contains(problem.key))
      {
        (problem.note ? notes : problems).append(problem.text);
      }
    }
    return {problems, notes};
  }

private:
  // ponytail: a node freed during the call without being reported as removed would
  // dangle; rolling back frees nodes, but tools that roll back fail, and failed calls
  // aren't checked
  std::set<mdl::Node*> m_nodes;
  std::set<mdl::Node*> m_added;
  std::set<mdl::Node*> m_seen;
  // ponytail: keys hold node addresses; removed nodes live on in the undo stack, so a
  // new node can't reuse one during the call
  std::set<std::tuple<const void*, const void*, int>> m_earlierProblems;
  std::vector<NotifierConnection> m_connections;
};

// Tools

enum class Kind
{
  ReadOnly,
  Additive,
  Destructive,
};

struct Tool
{
  const char* name;
  const char* description;
  const char* inputSchema;
  std::function<QJsonObject(MapWindow&, const Args&)> call;
  Kind kind = Kind::Destructive;
};

const Tool* findTool(const QString& name);
QString unknownArgumentError(const Tool& tool, const Args& args);

const std::vector<Tool>& tools()
{
  static const auto tools = std::vector<Tool>{
    {
      "get_map_info",
      "Returns the open map's path, game, format, world bounds, worldspawn properties, "
      "the game's description of worldspawn (which may give its scale), player size, "
      "the game's brush entity classes, object counts, groups, current "
      "selection and undo state.",
      R"({"type":"object","properties":{}})",
      [](MapWindow& window, const Args&) {
        auto& map = window.document().map();
        const auto* undoName = map.undoCommandName();
        const auto* redoName = map.redoCommandName();
        auto groups = QJsonArray{};
        for (const auto* group : allGroupNodes(map))
        {
          groups.append(QJsonObject{
            {"name", qs(group->group().name())},
            {"bounds", toJson(group->logicalBounds())},
          });
        }
        auto brushEntities = QJsonArray{};
        auto worldspawnDescription = QJsonValue{};
        for (const auto& definition : map.entityDefinitionManager().definitions())
        {
          if (definition.name == mdl::EntityPropertyValues::WorldspawnClassname)
          {
            worldspawnDescription = qs(definition.description);
          }
          if (
            mdl::getType(definition) == mdl::EntityDefinitionType::Brush
            && definition.name != mdl::EntityPropertyValues::WorldspawnClassname)
          {
            brushEntities.append(QJsonObject{
              {"classname", qs(definition.name)},
              {"description", qs(definition.description).section('\n', 0, 0).left(200)},
            });
          }
        }
        return jsonResult({
          {"path",
           map.persistent() ? QJsonValue{pathAsQString(map.path())} : QJsonValue{}},
          {"game", qs(map.gameInfo().gameConfig.name)},
          {"format", qs(mdl::formatName(map.worldNode().mapFormat()))},
          {"modified", map.modified()},
          {"worldBounds", toJson(map.worldBounds())},
          {"currentMaterial", qs(map.currentMaterialName())},
          {"worldspawn", properties(map.worldNode().entity())},
          {"worldspawnDescription", worldspawnDescription},
          {"player", playerJson(playerMetrics(map))},
          {"brushEntities", brushEntities},
          {"entityCount", qsizetype(allEntityNodes(map).size())},
          {"brushCount", qsizetype(allBrushNodes(map).size())},
          {"camera",
           view3D(window) ? QJsonValue{cameraInfo(view3D(window)->perspectiveCamera())}
                          : QJsonValue{}},
          {"groups", groups},
          {"selection", selectionInfo(map)},
          {"undo", undoName ? QJsonValue{qs(*undoName)} : QJsonValue{}},
          {"redo", redoName ? QJsonValue{qs(*redoName)} : QJsonValue{}},
        });
      },
      Kind::ReadOnly,
    },
    {
      "list_entities",
      "Lists entities (not worldspawn) with id, classname, properties, bounds and "
      "whether "
      "they are selected. Bounds are those of the entity's model, turned by its angle, "
      "when it has one: the class's box may only be a marker. Optionally filter by "
      "classname or by a box they intersect.",
      R"({"type":"object","properties":{
        "classname":{"type":"string","description":"Only list entities with this classname"},
        "within":{"$ref":"#/$defs/box"},
        "limit":{"type":"integer","description":"Maximum number of entities, default 100"}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        const auto classname = args["classname"].toString().toStdString();
        const auto limit = args["limit"].toInt(100);
        auto within = std::optional<vm::bbox3d>{};
        if (!readWithin(args, within))
        {
          return errorResult("'within' must be {min:[x,y,z], max:[x,y,z]}");
        }

        auto entities = QJsonArray{};
        auto total = 0;
        for (const auto* node : allEntityNodes(map))
        {
          if (
            (!classname.empty() && node->entity().classname() != classname)
            || (within && !within->intersects(occupiedBounds(*node))))
          {
            continue;
          }
          if (total++ < limit)
          {
            entities.append(QJsonObject{
              {"id", nodeId(*node)},
              {"classname", qs(node->entity().classname())},
              {"properties", properties(node->entity())},
              {"bounds", toJson(occupiedBounds(*node))},
              {"brushes", qsizetype(node->childCount())},
              {"selected", node->selected()},
            });
          }
        }
        return jsonResult({{"total", total}, {"entities", entities}});
      },
      Kind::ReadOnly,
    },
    {
      "list_brushes",
      "Lists brushes with their id, bounds, materials, owning entity (worldspawn for "
      "world "
      "brushes), group and whether they are selected. Optionally filter by a box they "
      "intersect or by material. 'detail' adds each face's outward normal, material "
      "and vertices, for exact shapes.",
      R"({"type":"object","properties":{
        "within":{"$ref":"#/$defs/box"},
        "material":{"type":"string","description":"Only brushes with a face using this material"},
        "detail":{"type":"boolean","description":"Include the faces"},
        "limit":{"type":"integer","description":"Maximum number of brushes, default 100"}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        const auto material = qs(args["material"].toString().toStdString());
        const auto limit = args["limit"].toInt(100);
        auto within = std::optional<vm::bbox3d>{};
        if (!readWithin(args, within))
        {
          return errorResult("'within' must be {min:[x,y,z], max:[x,y,z]}");
        }

        auto brushes = QJsonArray{};
        auto total = 0;
        for (const auto* node : allBrushNodes(map))
        {
          if (within && !within->intersects(node->logicalBounds()))
          {
            continue;
          }

          auto materials = QStringList{};
          for (const auto& face : node->brush().faces())
          {
            if (const auto name = qs(face.materialName()); !materials.contains(name))
            {
              materials.append(name);
            }
          }
          if (!material.isEmpty() && !materials.contains(material))
          {
            continue;
          }

          if (total++ < limit)
          {
            const auto* entity = node->entity();
            auto brush = QJsonObject{
              {"id", nodeId(*node)},
              {"bounds", toJson(node->logicalBounds())},
              {"materials", QJsonArray::fromStringList(materials)},
              {"faces", qsizetype(node->brush().faceCount())},
              {"entity", entity ? qs(entity->entity().classname()) : QString{}},
              {"selected", node->selected()},
            };
            if (const auto* group = node->containingGroup())
            {
              brush["group"] = qs(group->group().name());
            }
            if (args["detail"].toBool())
            {
              auto faces = QJsonArray{};
              for (const auto& face : node->brush().faces())
              {
                auto vertices = QJsonArray{};
                for (const auto& vertex : face.vertexPositions())
                {
                  vertices.append(toJson(vertex));
                }
                faces.append(QJsonObject{
                  {"normal", toJson(face.normal())},
                  {"material", qs(face.materialName())},
                  {"vertices", vertices},
                });
              }
              brush["faces"] = faces;
            }
            brushes.append(brush);
          }
        }
        return jsonResult({{"total", total}, {"brushes", brushes}});
      },
      Kind::ReadOnly,
    },
    {
      "select",
      "Changes the selection. Most editing tools act on the current selection. Mode "
      "'bounds' selects every group, brush and point entity fully inside the given box, "
      "or partly with 'partly' (inside a closed group, only the group); mode 'group' "
      "selects the groups with the given name; mode 'ids' selects the brushes and "
      "entities with the ids from list_brushes and list_entities. For those three "
      "modes, 'operation' can add them to the selection or remove them from it instead "
      "of replacing it. To select brushes and entities inside a group, name it in "
      "'inside': it is opened first, however deeply nested, and stays open, so what you "
      "create next goes into it; 'inside' \"\" returns to the top level.",
      R"({"type":"object","required":["mode"],"properties":{
        "mode":{"type":"string","enum":["all","none","invert","classname","material","bounds","group","ids"]},
        "ids":{"type":"array","items":{"type":"integer"}},
        "value":{"type":"string","description":"Classname, material or group name for those modes"},
        "bounds":{"$ref":"#/$defs/box"},
        "partly":{"type":"boolean","description":"Mode bounds: also what is partly inside the box"},
        "operation":{"type":"string","enum":["replace","add","remove"],"description":"Modes bounds and group, default replace"},
        "inside":{"type":"string","description":"Name of the group to select in, opened first; empty for the top level"}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        const auto mode = args["mode"].toString();
        const auto value = args["value"].toString().toStdString();
        const auto operation = args["operation"].toString("replace");
        if (operation != "replace" && operation != "add" && operation != "remove")
        {
          return errorResult("Unknown operation: " + operation);
        }
        const auto change = [&](const std::vector<mdl::Node*>& nodes) {
          auto transaction = mdl::Transaction{map, "Select"};
          if (operation == "remove")
          {
            mdl::deselectNodes(map, nodes);
          }
          else
          {
            if (operation == "replace")
            {
              mdl::deselectAll(map);
            }
            mdl::selectNodes(map, nodes);
          }
          transaction.commit();
        };
        if (
          operation != "replace" && mode != "bounds" && mode != "group" && mode != "ids")
        {
          return errorResult("'operation' only works with modes bounds, group and ids");
        }
        if (args.contains("inside"))
        {
          if (const auto error = enterGroup(map, args["inside"].toString()))
          {
            return errorResult(*error);
          }
        }

        if (mode == "all")
        {
          mdl::selectAllNodes(map);
        }
        else if (mode == "none")
        {
          mdl::deselectAll(map);
        }
        else if (mode == "invert")
        {
          mdl::invertNodeSelection(map);
        }
        else if (mode == "classname" || mode == "material")
        {
          if (value.empty())
          {
            return errorResult("'value' is required for mode " + mode);
          }
          auto transaction = mdl::Transaction{map, "Select"};
          mdl::deselectAll(map);
          mode == "classname" ? mdl::selectEntitiesWithClassname(map, value)
                              : mdl::selectBrushesWithMaterial(map, value);
          transaction.commit();
        }
        else if (mode == "bounds")
        {
          const auto bounds = toBBox(args["bounds"]);
          if (!bounds)
          {
            return errorResult("'bounds' must be {min:[x,y,z], max:[x,y,z]}");
          }
          const auto& editorContext = map.editorContext();
          const auto partly = args["partly"].toBool();
          const auto inside = [&](const vm::bbox3d& nodeBounds) {
            return partly ? boxesOverlap(*bounds, nodeBounds)
                          : bounds->contains(nodeBounds);
          };
          auto nodes = std::vector<mdl::Node*>{};
          for (auto* node : allGroupNodes(map))
          {
            if (inside(node->logicalBounds()) && editorContext.selectable(*node))
            {
              nodes.push_back(node);
            }
          }
          for (auto* node : allBrushNodes(map))
          {
            if (inside(node->logicalBounds()) && editorContext.selectable(*node))
            {
              nodes.push_back(node);
            }
          }
          for (auto* node : allEntityNodes(map))
          {
            if (
              !node->hasChildren() && inside(occupiedBounds(*node))
              && editorContext.selectable(*node))
            {
              nodes.push_back(node);
            }
          }
          change(nodes);
        }
        else if (mode == "ids")
        {
          auto ids = std::set<qint64>{};
          for (const auto& id : args["ids"].toArray())
          {
            ids.insert(id.toInteger());
          }
          const auto nodes = nodesWithIds(map, ids);
          if (ids.empty() || nodes.size() != ids.size())
          {
            return errorResult(QString{
              "Only %1 of the %2 ids are in the map; list them again, since cutting "
              "a brush gives its pieces new ids"}
                                 .arg(nodes.size())
                                 .arg(ids.size()));
          }
          for (const auto* node : nodes)
          {
            if (!map.editorContext().selectable(*node))
            {
              return errorResult(
                QString{"%1 can't be selected; name its group in 'inside'"}.arg(
                  nodeId(*node)));
            }
          }
          change(nodes);
        }
        else if (mode == "group")
        {
          auto nodes = std::vector<mdl::Node*>{};
          for (auto* group : allGroupNodes(map))
          {
            if (group->group().name() == value && map.editorContext().selectable(*group))
            {
              nodes.push_back(group);
            }
          }
          if (nodes.empty())
          {
            return errorResult("No selectable group named '" + qs(value) + "'");
          }
          change(nodes);
        }
        else
        {
          return errorResult("Unknown mode: " + mode);
        }
        auto result = selectionInfo(map);
        if (const auto* group = map.editorContext().currentGroup())
        {
          result["openGroup"] = qs(group->group().name());
        }
        return jsonResult(result);
      },
      Kind::Additive,
    },
    {
      "create_box_brush",
      "Creates an axis-aligned box brush and selects it. Uses the current material "
      "unless one is given.",
      R"({"type":"object","required":["min","max"],"properties":{
        "min":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},
        "max":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},
        "material":{"$ref":"#/$defs/material"}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        const auto bounds = toBBox(args);
        if (!bounds || !hasVolume(*bounds))
        {
          return errorResult(
            "'min' and 'max' must be [x,y,z] with min < max on every axis");
        }
        const auto materials =
          readFaceMaterials(args["material"], map.currentMaterialName());
        if (!materials)
        {
          return errorResult(MaterialError);
        }

        auto errors = QStringList{};
        auto brush = unwrap(
          brushBuilder(map).createCuboid(*bounds, defaultMaterial(*materials)), errors);
        if (!brush)
        {
          return errorResult("Could not create brush: " + errors.join("; "));
        }
        applyFaceMaterials(*brush, *materials);
        auto brushes = std::vector<mdl::Brush>{};
        brushes.push_back(std::move(*brush));
        return addBrushes(map, std::move(brushes), "Create Brush");
      },
      Kind::Additive,
    },
    {
      "create_entity",
      "Creates an entity from the game's entity definitions. Point entities are placed "
      "at "
      "'origin'. Brush entities (e.g. func_door) are made from the selected brushes. The "
      "new "
      "entity is selected.",
      R"({"type":"object","required":["classname"],"properties":{
        "classname":{"type":"string"},
        "origin":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},
        "properties":{"type":"object","additionalProperties":{"type":"string"}}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        const auto classname = args["classname"].toString().toStdString();
        const auto* definition = map.entityDefinitionManager().definition(classname);
        if (!definition)
        {
          return errorResult(
            "No entity definition for '" + qs(classname)
            + "'. Check the classname and that the game's entity definitions are "
              "loaded.");
        }

        auto transaction = mdl::Transaction{map, "Create " + classname};
        if (mdl::getType(*definition) == mdl::EntityDefinitionType::Point)
        {
          const auto origin = toVec3(args["origin"]);
          if (!origin)
          {
            transaction.cancel();
            return errorResult("Point entities need 'origin' as [x,y,z]");
          }
          if (!mdl::createPointEntity(map, *definition, *origin))
          {
            transaction.cancel();
            return errorResult("Could not create entity");
          }
        }
        else
        {
          if (!map.selection().hasOnlyBrushes())
          {
            transaction.cancel();
            return errorResult("Select the brushes for this brush entity first");
          }
          if (!mdl::createBrushEntity(map, *definition))
          {
            transaction.cancel();
            return errorResult("Could not create entity");
          }
        }

        const auto props = args["properties"].toObject();
        for (auto it = props.begin(); it != props.end(); ++it)
        {
          if (!mdl::setEntityProperty(
                map, it.key().toStdString(), it->toString().toStdString()))
          {
            transaction.cancel();
            return errorResult("Could not set property " + it.key());
          }
        }
        transaction.commit();
        return jsonResult(selectionInfo(map));
      },
      Kind::Additive,
    },
    {
      "set_entity_property",
      "Sets a property on the selected entities, or on worldspawn if no entity is "
      "selected. A null value removes the property.",
      R"({"type":"object","required":["key","value"],"properties":{
        "key":{"type":"string"},
        "value":{"type":["string","null"]}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        const auto key = args["key"].toString().toStdString();
        if (key.empty() || !args.contains("value"))
        {
          return errorResult(
            "'key' and 'value' are required (null removes the property)");
        }
        return boolResult(
          args["value"].isNull()
            ? mdl::removeEntityProperty(map, key)
            : mdl::setEntityProperty(map, key, args["value"].toString().toStdString()),
          "Could not change property");
      },
    },
    {
      "set_material",
      "Applies a material (texture) to all faces of the selected brushes, or to the "
      "selected faces.",
      R"({"type":"object","required":["material"],"properties":{"material":{"type":"string"}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        if (map.selection().allBrushFaces().empty())
        {
          return errorResult("Nothing selected");
        }
        return boolResult(
          mdl::setBrushFaceAttributes(
            map, {.materialName = args["material"].toString().toStdString()}),
          "Could not set material");
      },
    },
    {
      "translate_selection",
      "Moves the selection by a delta.",
      R"({"type":"object","required":["delta"],"properties":{
        "delta":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        const auto delta = toVec3(args["delta"]);
        if (!delta)
        {
          return errorResult("'delta' must be [x,y,z]");
        }
        return boolResult(
          mdl::translateSelection(map, *delta), "Could not move selection");
      },
    },
    {
      "stretch",
      "Stretches the map at a plane across an axis, to make rooms bigger or smaller or "
      "move them: everything past the plane on 'side' moves by 'by' along the axis, and "
      "brushes crossing the plane get longer or shorter, so walls, floors, ceilings and "
      "fills follow. Lay the plane through open space where only those cross it, not "
      "through stairs or a prop, and limit it with 'within' to the room or area to "
      "change: otherwise everything past the plane anywhere in the map moves. Vertices "
      "exactly on the plane stay; entities move when their origin is past it, and "
      "'within' takes what shares some volume with the box (touching isn't enough). "
      "Example: to lower a room's ceiling at z 256 by 64, use "
      "axis z, at 200, side +, by -64 and the room's bounds as 'within'.",
      R"({"type":"object","required":["axis","at","side","by"],"properties":{
        "axis":{"type":"string","enum":["x","y","z"]},
        "at":{"type":"number","description":"Where the plane crosses the axis"},
        "side":{"type":"string","enum":["+","-"],"description":"Which side of the plane moves"},
        "by":{"type":"number","description":"How far it moves along the axis; negative moves toward -"},
        "within":{"$ref":"#/$defs/box","description":"Only change brushes and entities overlapping this box when the call runs: in a batch, also what an earlier call moved into it"}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        const auto axisName = args["axis"].toString();
        const auto axis = axisName == "x"   ? 0
                          : axisName == "y" ? 1
                          : axisName == "z" ? 2
                                            : -1;
        const auto side = args["side"].toString();
        const auto by = args["by"].toDouble();
        if (
          axis < 0 || (side != "+" && side != "-") || !args["at"].isDouble() || by == 0.0)
        {
          return errorResult(
            "Need 'axis' x, y or z, a number 'at', 'side' + or - and a non-zero 'by'");
        }
        const auto at = args["at"].toDouble();
        auto within = std::optional<vm::bbox3d>{};
        if (!readWithin(args, within))
        {
          return errorResult("'within' must be {min:[x,y,z], max:[x,y,z]}");
        }
        // a plain copy, because GCC wrongly warns that *within may be uninitialized
        const auto limited = within.has_value();
        const auto limit = within.value_or(vm::bbox3d{});
        const auto inScope = [&](const vm::bbox3d& bounds) {
          return !limited || boxesOverlap(limit, bounds);
        };
        const auto past = [&](const vm::vec3d& point) {
          return side == "+" ? point[size_t(axis)] > at : point[size_t(axis)] < at;
        };
        auto delta = vm::vec3d{0, 0, 0};
        delta[size_t(axis)] = by;
        const auto move = vm::translation_matrix(delta);

        auto updates = std::vector<std::pair<mdl::Node*, mdl::NodeContents>>{};
        auto failed = QStringList{};
        auto moved = qsizetype{0};
        auto stretched = qsizetype{0};
        for (auto* node : allBrushNodes(map))
        {
          if (!inScope(node->logicalBounds()))
          {
            continue;
          }
          auto vertices = node->brush().vertexPositions();
          std::erase_if(vertices, [&](const auto& vertex) { return !past(vertex); });
          if (vertices.empty())
          {
            continue;
          }
          auto brush = node->brush();
          const auto whole = vertices.size() == brush.vertexCount();
          // a brush that crosses the plane turns inside out if what moves passes what
          // stays, and the vertex move would quietly make a different brush of it
          auto staying = brush.vertexPositions();
          std::erase_if(staying, past);
          const auto passes = std::ranges::any_of(vertices, [&](const auto& vertex) {
            return std::ranges::any_of(staying, [&](const auto& other) {
              const auto movedTo = vertex[size_t(axis)] + by;
              const auto stays = other[size_t(axis)];
              return side == "+" ? movedTo <= stays : movedTo >= stays;
            });
          });
          const auto result =
            whole ? brush.transform(map.worldBounds(), move, false)
                  : brush.transformVertices(map.worldBounds(), vertices, move);
          if (passes || !result)
          {
            failed.append(
              describe(map, *node) + " at " + boundsText(node->logicalBounds()));
            continue;
          }
          ++(whole ? moved : stretched);
          updates.emplace_back(node, mdl::NodeContents{std::move(brush)});
        }
        for (auto* node : pointEntityNodes(map))
        {
          if (inScope(occupiedBounds(*node)) && past(node->entity().origin()))
          {
            auto entity = node->entity();
            entity.setOrigin(entity.origin() + delta);
            ++moved;
            updates.emplace_back(node, mdl::NodeContents{std::move(entity)});
          }
        }
        if (!failed.isEmpty())
        {
          return errorResult(
            "Nothing changed: these brushes would turn inside out or fall apart, so the "
            "plane or the distance must change: "
            + failed.join("; "));
        }
        if (updates.empty())
        {
          return errorResult("Nothing is past the plane");
        }
        if (!mdl::updateNodeContents(map, "Stretch", std::move(updates)))
        {
          return errorResult("Could not stretch");
        }
        return jsonResult({{"moved", moved}, {"stretched", stretched}});
      },
    },
    {
      "rotate_selection",
      "Rotates the selection around an axis. The center defaults to the selection's "
      "center.",
      R"({"type":"object","required":["axis","degrees"],"properties":{
        "axis":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3,"description":"e.g. [0,0,1] for yaw"},
        "degrees":{"type":"number"},
        "center":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        const auto axis = toVec3(args["axis"]);
        const auto center = transformationCenter(map, args);
        if (!axis || vm::squared_length(*axis) == 0.0 || !center)
        {
          return errorResult(
            "Need a non-zero 'axis' [x,y,z] and a selection or 'center'");
        }
        return boolResult(
          mdl::rotateSelection(
            map,
            *center,
            vm::normalize(*axis),
            vm::to_radians(args["degrees"].toDouble())),
          "Could not rotate selection");
      },
    },
    {
      "scale_selection",
      "Scales the selection by per-axis factors around 'center' (default: the "
      "selection's center), or so that it fills 'bounds' exactly, such as to give one "
      "brush new bounds.",
      R"({"type":"object","properties":{
        "factors":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},
        "center":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},
        "bounds":{"$ref":"#/$defs/box"}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        if (args.contains("bounds"))
        {
          const auto bounds = toBBox(args["bounds"]);
          const auto selected = map.selectionBounds();
          if (!bounds || !hasVolume(*bounds) || !selected)
          {
            return errorResult(
              "Need a selection and 'bounds' with min < max on every axis");
          }
          return boolResult(
            mdl::scaleSelection(map, *selected, *bounds), "Could not scale selection");
        }
        const auto factors = toVec3(args["factors"]);
        const auto center = transformationCenter(map, args);
        if (!factors || !center)
        {
          return errorResult("Need 'factors' [x,y,z] and a selection or 'center'");
        }
        return boolResult(
          mdl::scaleSelection(map, *center, *factors), "Could not scale selection");
      },
    },
    {
      "duplicate_selection",
      "Duplicates the selected objects in place and selects the copies.",
      R"({"type":"object","properties":{}})",
      [](MapWindow& window, const Args&) {
        auto& map = window.document().map();
        if (!map.selection().hasNodes())
        {
          return errorResult("Nothing selected");
        }
        mdl::duplicateSelectedNodes(map);
        return jsonResult(selectionInfo(map));
      },
      Kind::Additive,
    },
    {
      "delete_selection",
      "Deletes the selected objects.",
      R"({"type":"object","properties":{}})",
      [](MapWindow& window, const Args&) {
        auto& map = window.document().map();
        if (!map.selection().hasNodes())
        {
          return errorResult("Nothing selected");
        }
        mdl::removeSelectedNodes(map);
        return textResult("ok");
      },
    },
    {
      "csg",
      "Runs a CSG operation on the selected brushes. subtract: the selected brushes are "
      "cut out of the brushes they touch. hollow: turns brushes into rooms with walls "
      "'thickness' thick (default: the grid size). To build rooms, build_voids is "
      "usually better.",
      R"({"type":"object","required":["operation"],"properties":{
        "operation":{"type":"string","enum":["merge","subtract","intersect","hollow"]},
        "thickness":{"type":"number","description":"Wall thickness for hollow"}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        const auto operation = args["operation"].toString();
        if (args.contains("thickness") && args["thickness"].toDouble() <= 0)
        {
          return errorResult("'thickness' must be positive");
        }
        const auto hollow = [&] {
          return args.contains("thickness")
                   ? mdl::csgHollow(map, args["thickness"].toDouble())
                   : mdl::csgHollow(map);
        };
        const auto success = operation == "merge"       ? mdl::csgConvexMerge(map)
                             : operation == "subtract"  ? mdl::csgSubtract(map)
                             : operation == "intersect" ? mdl::csgIntersect(map)
                             : operation == "hollow"    ? hollow()
                                                        : false;
        return boolResult(success, "CSG " + operation + " failed");
      },
    },
    {
      "undo",
      "Undoes the last change.",
      R"({"type":"object","properties":{}})",
      [](MapWindow& window, const Args&) {
        auto& map = window.document().map();
        const auto* name = map.undoCommandName();
        if (!name)
        {
          return errorResult("Nothing to undo");
        }
        const auto undone = qs(*name);
        map.undoCommand();
        return textResult("Undid " + undone);
      },
    },
    {
      "redo",
      "Redoes the last undone change.",
      R"({"type":"object","properties":{}})",
      [](MapWindow& window, const Args&) {
        auto& map = window.document().map();
        const auto* name = map.redoCommandName();
        if (!name)
        {
          return errorResult("Nothing to redo");
        }
        const auto redone = qs(*name);
        map.redoCommand();
        return textResult("Redid " + redone);
      },
    },
    {
      "save",
      "Saves the map. 'path' is required if the map has never been saved. 'path' must be "
      "an absolute .map path and must not overwrite a file other than the map's own.",
      R"({"type":"object","properties":{"path":{"type":"string"}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        const auto path = args["path"].toString();
        if (path.isEmpty() && !map.persistent())
        {
          return errorResult("The map has no file yet; pass 'path'");
        }

        // the path comes from a remote client, so never let it clobber unrelated files
        if (!path.isEmpty())
        {
          const auto target = pathFromQString(path);
          if (!target.is_absolute() || !path.endsWith(".map", Qt::CaseInsensitive))
          {
            return errorResult("'path' must be an absolute path ending in .map");
          }
          auto ec = std::error_code{};
          if (
            std::filesystem::exists(target, ec)
            && !(map.persistent() && std::filesystem::equivalent(target, map.path(), ec)))
          {
            return errorResult(
              "Refusing to overwrite existing file " + path
              + "; choose a new path or save without 'path'");
          }
        }

        auto error = std::string{};
        const auto success =
          (path.isEmpty() ? map.save() : map.saveAs(pathFromQString(path)))
          | kdl::if_error([&](const auto& e) { error = e.msg; }) | kdl::is_success();
        return success ? textResult("Saved " + pathAsQString(map.path()))
                       : errorResult("Could not save: " + qs(error));
      },
    },
    {
      "set_camera",
      "Moves the 3D view's camera, which is the user's view. Give 'position' and/or "
      "'target' (a point to look at), or set 'focus_selection' to frame the selection. "
      "Returns the new camera. To only take a look, give the camera to screenshot "
      "instead.",
      R"({"type":"object","properties":{
        "position":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},
        "target":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},
        "focus_selection":{"type":"boolean"}}})",
      [](MapWindow& window, const Args& args) {
        auto* view = view3D(window);
        if (!view)
        {
          return errorResult("There is no 3D view");
        }
        auto& camera = view->perspectiveCamera();

        if (args["focus_selection"].toBool())
        {
          if (!window.document().map().selection().hasNodes())
          {
            return errorResult("Nothing selected");
          }
          static_cast<MapView&>(*view).focusCameraOnSelection(false);
          return jsonResult(cameraInfo(camera));
        }

        if (const auto error = aimCamera(camera, args))
        {
          return errorResult(*error);
        }
        return jsonResult(cameraInfo(camera));
      },
      Kind::ReadOnly,
    },
    {
      "screenshot",
      "Returns a PNG of the 3D view, to check the result of changes, with the camera it "
      "was taken from. Give 'position' and/or 'target' (a point to look at) to take it "
      "from there without moving the user's view. It warns when the camera is inside a "
      "brush or a brush hides the target; 'ahead' is how far the camera looks before it "
      "meets a brush, left out when it meets none. render_view gives exact top and side "
      "plans.",
      R"({"type":"object","properties":{
        "position":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},
        "target":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3}}})",
      [](MapWindow& window, const Args& args) {
        auto* view = view3D(window);
        if (!view || !view->isVisible())
        {
          return errorResult(
            "The 3D view is not visible (the window may be minimized or the view hidden "
            "in the layout); ask the user to show it, or use render_view");
        }
        // grabFramebuffer renders offscreen right away, so the user's camera can be
        // borrowed for the shot and put back before the view next paints on screen
        auto& camera = view->perspectiveCamera();
        const auto position = camera.position();
        const auto direction = camera.direction();
        const auto up = camera.up();
        if (const auto error = aimCamera(camera, args))
        {
          return errorResult(*error);
        }
        auto info = cameraInfo(camera);
        info["fov"] = camera.fov();
        auto& map = window.document().map();
        const auto eye = vm::vec3d{camera.position()};
        auto warnings = QJsonArray{};
        if (insideBrush(map, eye))
        {
          warnings.append(
            "The camera is inside a brush, so the view shows what lies beyond it; move "
            "it into open space");
        }
        else if (
          const auto ahead = distanceToBrush(map, eye, vm::vec3d{camera.direction()}))
        {
          info["ahead"] = *ahead;
          const auto target =
            args.contains("target") ? toVec3(args["target"]) : std::optional<vm::vec3d>{};
          if (target && *ahead < vm::distance(eye, *target) - 1)
          {
            warnings.append(
              QString{"A brush %1 units in front of the camera hides the "
                      "target; move the camera to the target's side of it"}
                .arg(*ahead));
          }
        }
        if (!warnings.isEmpty())
        {
          info["warnings"] = warnings;
        }
        const auto image = view->grabFramebuffer();
        camera.moveTo(position);
        camera.setDirection(direction, up);
        return QJsonObject{
          {"content", QJsonArray{imageContent(image), jsonContent(info)}},
        };
      },
      Kind::ReadOnly,
    },
    {
      "probe",
      "Reports what is at each point: the brushes and entities containing it, the floor "
      "below and ceiling above (the nearest world brush surfaces straight down and up) "
      "with the headroom between them, and whether the player fits standing on that "
      "floor, clear of world brushes, or only crouching if set_player gave a crouched "
      "height. 'entitiesInTheWay' lists entities whose models "
      "take up the player's space there: whether they block depends on the game (a "
      "prop may, a door in its doorway is expected). Use it to check heights, headroom, "
      "doorways and where things can stand.",
      R"({"type":"object","required":["points"],"properties":{
        "points":{"type":"array","minItems":1,"maxItems":64,"items":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3}}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        const auto pointArray = args["points"].toArray();
        if (pointArray.isEmpty() || pointArray.size() > 64)
        {
          return errorResult("Need 1 to 64 'points'");
        }
        const auto player = playerMetrics(map);
        auto results = QJsonArray{};
        for (const auto& value : pointArray)
        {
          const auto point = toVec3(value);
          if (!point)
          {
            return errorResult("Each point must be [x,y,z]");
          }
          auto inside = QJsonArray{};
          for (const auto* node : allBrushNodes(map))
          {
            if (
              node->logicalBounds().contains(*point)
              && node->brush().containsPoint(*point))
            {
              inside.append(describe(map, *node));
            }
          }
          for (const auto* node : pointEntityNodes(map))
          {
            if (occupiedBounds(*node).contains(*point))
            {
              inside.append(describe(*node));
            }
          }
          auto result = QJsonObject{{"point", toJson(*point)}, {"inside", inside}};

          const auto below = distanceToBrush(map, *point, vm::vec3d{0, 0, -1});
          const auto above = distanceToBrush(map, *point, vm::vec3d{0, 0, 1});
          if (below)
          {
            result["floor"] = point->z() - *below;
          }
          if (above)
          {
            result["ceiling"] = point->z() + *above;
          }
          if (below && above)
          {
            result["headroom"] = *below + *above;
          }
          if (below && player.size)
          {
            const auto half = vm::vec3d{player.size->x(), player.size->y(), 0} / 2.0;
            const auto feet = vm::vec3d{point->x(), point->y(), point->z() - *below};
            const auto box =
              vm::bbox3d{feet - half, feet + half + vm::vec3d{0, 0, player.size->z()}};
            auto blocked = QJsonArray{};
            for (const auto* node : structuralBrushNodes(map))
            {
              if (brushOverlapsBox(map, node->brush(), box))
              {
                blocked.append(
                  describe(map, *node) + " at " + boundsText(node->logicalBounds()));
              }
            }
            result["playerFits"] = blocked.isEmpty();
            if (!blocked.isEmpty())
            {
              result["blockedBy"] = blocked;
              if (player.crouch)
              {
                const auto low = playerBox(feet, *player.size, *player.crouch);
                result["crouchFits"] =
                  std::ranges::none_of(structuralBrushNodes(map), [&](const auto* node) {
                    return brushOverlapsBox(map, node->brush(), low);
                  });
              }
            }
            // Whether an entity blocks the player depends on the game: a prop may, a
            // door in its doorway is expected. So they are listed, not counted.
            auto inTheWay = QJsonArray{};
            for (const auto* node : pointEntityNodes(map))
            {
              if (
                node->entity().classname() != "info_player_start"
                && boxesOverlap(solidBounds(*node), box))
              {
                inTheWay.append(
                  describe(*node) + " at " + boundsText(occupiedBounds(*node)));
              }
            }
            if (!inTheWay.isEmpty())
            {
              result["entitiesInTheWay"] = inTheWay;
            }
          }
          results.append(result);
        }
        return jsonResult({{"points", results}});
      },
      Kind::ReadOnly,
    },
    {
      "set_player",
      "Stores the player's heights that the game doesn't tell the editor in the map's "
      "worldspawn, under keys starting with _tb_ that games ignore: the height it "
      "crouches to, the highest step it walks up and the highest ledge it jumps onto. "
      "Problem reports, probe and reach use them. Take them from the game's code or "
      "documentation, or ask the user; never guess. 0 removes one.",
      R"({"type":"object","properties":{
        "crouchHeight":{"type":"number","description":"Height when crouched; leave out if the player can't crouch"},
        "stepHeight":{"type":"number","description":"Highest step the player walks up"},
        "jumpHeight":{"type":"number","description":"Highest ledge the player can jump onto"}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        auto entity = map.worldNode().entity();
        auto changed = false;
        for (const auto& [name, key] : PlayerKeys)
        {
          if (!args.contains(name))
          {
            continue;
          }
          const auto value = args[name].toDouble(-1);
          if (value < 0)
          {
            return errorResult(
              QString{"'%1' must be a number, 0 to remove it"}.arg(name));
          }
          value == 0
            ? entity.removeProperty(key)
            : entity.addOrUpdateProperty(key, QString::number(value).toStdString());
          changed = true;
        }
        if (!changed)
        {
          return errorResult("Give crouchHeight, stepHeight or jumpHeight");
        }
        mdl::updateNodeContents(
          map, "Set Player", {{&map.worldNode(), mdl::NodeContents{std::move(entity)}}});
        return jsonResult(playerJson(playerMetrics(map)));
      },
      Kind::Additive,
    },
    {
      "reach",
      "Finds where the player can get to from the player start, or from 'from', and "
      "which rooms (groups) and 'points' it can't reach. Mode fly moves the player in "
      "any direction where it fits, for games where it flies, swims or digs; walk keeps "
      "it on floors, stepping up to the step height, jumping up to the jump height and "
      "dropping any distance (set_player stores those heights). Only world brushes "
      "block, so check doors and other brush entities yourself. The player is as tall as "
      "its crouched height if set_player gave one. It tries places 'cell' units apart, "
      "default 16, so a gap barely wider than the player may be missed. A room's "
      "reachedShare is the share of the places where the player fits in it that were "
      "reached, with a few 'unreached' places. Walking, the tops of crates, ledges and "
      "platforms too high to climb count as unreached too, so below 1 only means "
      "something to check against the design: whether a part of the room meant to be "
      "entered is cut off. A point's playerFits is false where the player can't stand "
      "at all, such as against a wall.",
      R"({"type":"object","required":["mode"],"properties":{
        "mode":{"type":"string","enum":["fly","walk"]},
        "from":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3,"description":"Where the player starts; default the player start"},
        "points":{"type":"array","maxItems":64,"items":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"description":"Points to check besides the rooms"},
        "cell":{"type":"number","description":"Distance between the places tried, default 16"}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        const auto mode = args["mode"].toString();
        if (mode != "fly" && mode != "walk")
        {
          return errorResult("'mode' must be fly or walk");
        }
        const auto player = playerMetrics(map);
        if (!player.size)
        {
          return errorResult(
            "The game defines no player start, so the player's size is unknown");
        }
        if (mode == "walk" && !player.step)
        {
          return errorResult(
            "walk needs the player's step height: store it with set_player, taking it "
            "from the game's code or documentation, or asking the user");
        }
        const auto height = player.crouch.value_or(player.size->z());
        const auto climb = std::max(player.step.value_or(0), player.jump.value_or(0));
        const auto cell = args["cell"].toDouble(16);
        if (cell < 1)
        {
          return errorResult("'cell' must be at least 1");
        }

        auto solids = std::vector<const mdl::BrushNode*>{};
        auto extent = std::optional<vm::bbox3d>{};
        for (const auto* node : structuralBrushNodes(map))
        {
          solids.push_back(node);
          extent =
            extent ? vm::merge(*extent, node->logicalBounds()) : node->logicalBounds();
        }
        if (!extent)
        {
          return errorResult("The map has no world brushes");
        }
        const auto domain = extent->expand(std::max(player.size->z(), cell) + cell);
        // ponytail: brush face planes only, without edge-edge tests, so a box near a
        // slanted edge can count as blocked though it isn't; exact for box brushes
        const auto blocked = [&](const vm::bbox3d& box) {
          return std::ranges::any_of(solids, [&](const auto* node) {
            if (!boxesOverlap(node->logicalBounds(), box))
            {
              return false;
            }
            return std::ranges::none_of(node->brush().faces(), [&](const auto& face) {
              const auto& normal = face.boundary().normal;
              const auto corner = vm::vec3d{
                normal.x() > 0 ? box.min.x() : box.max.x(),
                normal.y() > 0 ? box.min.y() : box.max.y(),
                normal.z() > 0 ? box.min.z() : box.max.z()};
              return face.boundary().point_distance(corner) >= -0.01;
            });
          });
        };
        const auto fits = [&](const vm::vec3d& feet) {
          return domain.contains(feet) && !blocked(playerBox(feet, *player.size, height));
        };
        const auto floorBelow = [&](const vm::vec3d& point) {
          auto nearest = std::optional<double>{};
          const auto ray = vm::ray3d{point, vm::vec3d{0, 0, -1}};
          for (const auto* node : solids)
          {
            const auto& bounds = node->logicalBounds();
            if (
              point.x() < bounds.min.x() || point.x() > bounds.max.x()
              || point.y() < bounds.min.y() || point.y() > bounds.max.y()
              || bounds.min.z() > point.z())
            {
              continue;
            }
            for (const auto& face : node->brush().faces())
            {
              if (const auto distance = face.intersectWithRay(ray))
              {
                nearest = nearest ? std::min(*nearest, *distance) : *distance;
              }
            }
          }
          return nearest ? std::optional{point.z() - *nearest} : std::nullopt;
        };
        // the player rests on the highest floor anywhere under it, such as the edge of
        // a step it is about to walk onto
        const auto floorUnder = [&](const vm::vec3d& point) {
          const auto x = player.size->x() / 2 - 0.01;
          const auto y = player.size->y() / 2 - 0.01;
          auto highest = std::optional<double>{};
          for (const auto& corner : std::array<vm::vec3d, 5>{
                 {{0, 0, 0}, {-x, -y, 0}, {x, -y, 0}, {-x, y, 0}, {x, y, 0}}})
          {
            if (const auto floor = floorBelow(point + corner))
            {
              highest = highest ? std::max(*highest, *floor) : *floor;
            }
          }
          return highest;
        };
        const auto solidAt = [&](const vm::vec3d& point) {
          return std::ranges::any_of(solids, [&](const auto* node) {
            return node->logicalBounds().contains(point)
                   && node->brush().containsPoint(point);
          });
        };

        auto start =
          args.contains("from") ? toVec3(args["from"]) : std::optional<vm::vec3d>{};
        if (args.contains("from") && !start)
        {
          return errorResult("'from' must be [x,y,z]");
        }
        if (!start)
        {
          for (const auto* node : pointEntityNodes(map))
          {
            if (node->entity().classname() == "info_player_start")
            {
              start = node->entity().origin();
              break;
            }
          }
        }
        if (!start)
        {
          return errorResult("The map has no info_player_start; give 'from'");
        }
        // stand the player on the floor under the start, if there is one close by
        auto feet = *start;
        if (const auto floor = floorUnder(*start + vm::vec3d{0, 0, 0.01});
            floor && start->z() - *floor <= player.size->z())
        {
          feet = vm::vec3d{start->x(), start->y(), *floor};
        }
        if (!fits(feet))
        {
          return errorResult(
            "The player doesn't fit at " + pointText(feet)
            + ", inside or too close to a brush; "
            + (args.contains("from") ? "move 'from' into open space" : "move the info_player_start, or give 'from'"));
        }

        // places on a grid through the start, by their indices from the domain's corner
        const auto offset = vm::vec3d{
          std::floor((feet.x() - domain.min.x()) / cell),
          std::floor((feet.y() - domain.min.y()) / cell),
          std::floor((feet.z() - domain.min.z()) / cell)};
        const auto origin = feet - offset * cell;
        const auto counts = vm::vec<qint64, 3>{
          qint64((domain.max.x() - origin.x()) / cell) + 1,
          qint64((domain.max.y() - origin.y()) / cell) + 1,
          qint64((domain.max.z() - origin.z()) / cell) + 1};
        constexpr auto MaxPlaces = qint64{4'000'000};
        if (counts.x() * counts.y() * (mode == "fly" ? counts.z() : 1) > MaxPlaces)
        {
          return errorResult(
            "The map is too big to search at this 'cell'; pass a larger one");
        }
        const auto at = [&](const qint64 i, const qint64 j) {
          return vm::vec3d{
            origin.x() + double(i) * cell, origin.y() + double(j) * cell, 0};
        };

        auto reached = std::vector<vm::vec3d>{};
        if (mode == "fly")
        {
          auto seen = std::vector<bool>(size_t(counts.x() * counts.y() * counts.z()));
          const auto index = [&](const qint64 i, const qint64 j, const qint64 k) {
            return size_t((k * counts.y() + j) * counts.x() + i);
          };
          auto queue = std::deque<std::array<qint64, 3>>{};
          const auto first =
            std::array{qint64(offset.x()), qint64(offset.y()), qint64(offset.z())};
          seen[index(first[0], first[1], first[2])] = true;
          queue.push_back(first);
          while (!queue.empty())
          {
            const auto [i, j, k] = queue.front();
            queue.pop_front();
            const auto here = at(i, j) + vm::vec3d{0, 0, origin.z() + double(k) * cell};
            reached.push_back(here);
            for (const auto& [di, dj, dk] : std::array<std::array<qint64, 3>, 6>{
                   {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}}})
            {
              const auto ni = i + di, nj = j + dj, nk = k + dk;
              if (
                ni < 0 || nj < 0 || nk < 0 || ni >= counts.x() || nj >= counts.y()
                || nk >= counts.z() || seen[index(ni, nj, nk)])
              {
                continue;
              }
              seen[index(ni, nj, nk)] = true;
              if (fits(at(ni, nj) + vm::vec3d{0, 0, origin.z() + double(nk) * cell}))
              {
                queue.push_back({ni, nj, nk});
              }
            }
          }
        }
        else
        {
          // a place is a column and the height of the floor the player stands on there
          auto seen = std::set<std::tuple<qint64, qint64, qint64>>{};
          auto queue = std::deque<std::tuple<qint64, qint64, double>>{};
          const auto key = [](const qint64 i, const qint64 j, const double z) {
            return std::tuple{i, j, qint64(std::round(z * 8))};
          };
          seen.insert(key(qint64(offset.x()), qint64(offset.y()), feet.z()));
          queue.emplace_back(qint64(offset.x()), qint64(offset.y()), feet.z());
          while (!queue.empty() && qint64(seen.size()) < MaxPlaces)
          {
            const auto [i, j, z] = queue.front();
            queue.pop_front();
            const auto here = at(i, j) + vm::vec3d{0, 0, z};
            reached.push_back(here);
            for (const auto& [di, dj] :
                 std::array<std::array<qint64, 2>, 4>{{{1, 0}, {-1, 0}, {0, 1}, {0, -1}}})
            {
              const auto ni = i + di, nj = j + dj;
              const auto column = at(ni, nj);
              // look for a floor no higher than the player can climb, from below any
              // brush in the way above that height
              auto top = column + vm::vec3d{0, 0, z + climb + 0.01};
              if (solidAt(top))
              {
                top = column + vm::vec3d{0, 0, z + 0.01};
              }
              const auto floor = floorUnder(top);
              if (!floor || *floor < domain.min.z() || *floor - z > climb + 0.01)
              {
                continue;
              }
              const auto next = column + vm::vec3d{0, 0, *floor};
              // climbing up happens where the player stands, so it must fit there higher
              if (
                seen.contains(key(ni, nj, *floor)) || !fits(next)
                || (*floor > z && !fits(vm::vec3d{here.x(), here.y(), *floor})))
              {
                continue;
              }
              seen.insert(key(ni, nj, *floor));
              queue.emplace_back(ni, nj, *floor);
            }
          }
        }

        const auto near = [&](const vm::vec3d& point) {
          return std::ranges::any_of(reached, [&](const auto& place) {
            return vm::bbox3d{
              place - vm::vec3d{cell, cell, cell},
              place + vm::vec3d{cell, cell, height + cell}}
              .contains(point);
          });
        };
        // the places in a room the search could reach, found the way the search does
        const auto openPlaces = [&](const vm::bbox3d& bounds) {
          const auto first = [&](const size_t axis) {
            return qint64(std::ceil((bounds.min[axis] - origin[axis]) / cell));
          };
          const auto last = [&](const size_t axis) {
            return qint64(std::floor((bounds.max[axis] - origin[axis]) / cell));
          };
          auto places = std::map<std::tuple<qint64, qint64, qint64>, vm::vec3d>{};
          for (auto i = first(0); i <= last(0); ++i)
          {
            for (auto j = first(1); j <= last(1); ++j)
            {
              for (auto k = first(2); k <= last(2); ++k)
              {
                auto place = at(i, j) + vm::vec3d{0, 0, origin.z() + double(k) * cell};
                if (mode == "walk")
                {
                  const auto floor = floorUnder(place + vm::vec3d{0, 0, 0.01});
                  if (!floor)
                  {
                    continue;
                  }
                  place[2] = *floor;
                }
                if (bounds.contains(place + vm::vec3d{0, 0, 1}) && fits(place))
                {
                  places.emplace(
                    std::tuple{i, j, qint64(std::round(place.z() * 8))}, place);
                }
              }
            }
          }
          return places;
        };
        const auto placeKey = [&](const vm::vec3d& place) {
          return std::tuple{
            qint64(std::round((place.x() - origin.x()) / cell)),
            qint64(std::round((place.y() - origin.y()) / cell)),
            qint64(std::round(place.z() * 8))};
        };
        auto reachedKeys = std::set<std::tuple<qint64, qint64, qint64>>{};
        for (const auto& place : reached)
        {
          reachedKeys.insert(placeKey(place));
        }
        auto rooms = QJsonArray{};
        auto unreachable = QJsonArray{};
        for (const auto* group : allGroupNodes(map))
        {
          const auto& bounds = group->logicalBounds();
          const auto inRoom = std::ranges::count_if(reached, [&](const auto& place) {
            return bounds.contains(place + vm::vec3d{0, 0, 1});
          });
          const auto name = qs(group->group().name());
          auto room = QJsonObject{{"name", name}, {"reachable", inRoom > 0}};
          // Rooms are measured without a strip along their sides as wide as half the
          // player, where it never fits, so that the tops of the room's walls don't
          // count. ponytail: walls thicker than that still count their tops
          const auto edge = vm::vec3d{player.size->x() / 2, player.size->y() / 2, 0};
          const auto inner = vm::bbox3d{bounds.min + edge, bounds.max - edge};
          if (const auto open = openPlaces(inner); inRoom > 0 && !open.empty()
                                                   && inner.min.x() < inner.max.x()
                                                   && inner.min.y() < inner.max.y())
          {
            auto missed = std::vector<vm::vec3d>{};
            for (const auto& [key, place] : open)
            {
              if (!reachedKeys.contains(key))
              {
                missed.push_back(place);
              }
            }
            const auto total = double(open.size());
            room["reachedShare"] =
              std::round(std::min(1.0, (total - double(missed.size())) / total) * 100)
              / 100;
            if (!missed.empty())
            {
              // a few places spread through the missed ones, for probing or a screenshot
              auto samples = QJsonArray{};
              for (const auto n : {size_t{0}, missed.size() / 2, missed.size() - 1})
              {
                if (!samples.contains(toJson(missed[n])))
                {
                  samples.append(toJson(missed[n]));
                }
              }
              room["unreached"] = samples;
            }
          }
          rooms.append(room);
          if (inRoom == 0)
          {
            unreachable.append(name);
          }
        }
        auto points = QJsonArray{};
        for (const auto& value : args["points"].toArray())
        {
          const auto point = toVec3(value);
          if (!point)
          {
            return errorResult("Each point must be [x,y,z]");
          }
          auto standing = *point;
          if (const auto floor = floorUnder(*point + vm::vec3d{0, 0, 0.01});
              floor && point->z() - *floor <= height)
          {
            standing[2] = *floor;
          }
          points.append(QJsonObject{
            {"point", toJson(*point)},
            {"reachable", near(*point)},
            {"playerFits", fits(standing)}});
        }
        auto result = QJsonObject{
          {"mode", mode},
          {"from", toJson(feet)},
          {"playerHeight", height},
          {"places", qsizetype(reached.size())},
          {"rooms", rooms},
          {"unreachableRooms", unreachable},
        };
        if (!points.isEmpty())
        {
          result["points"] = points;
        }
        return jsonResult(result);
      },
      Kind::ReadOnly,
    },
    {
      "list_issues",
      "Lists the problems the editor finds in the map, as in its issue browser: missing "
      "properties, empty groups and entities, brushes outside the world, and so on. "
      "Empty property values usually come from a class's defaults and are meant to stay "
      "empty; don't make up values for them.",
      R"({"type":"object","properties":{
        "limit":{"type":"integer","description":"Maximum number of issues, default 100"}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        const auto limit = args["limit"].toInt(100);
        if (limit < 1)
        {
          return errorResult("'limit' must be positive");
        }
        const auto validators = map.worldNode().registeredValidators();
        auto issues = QJsonArray{};
        auto total = 0;
        for (auto* node :
             mdl::collectDescendants(std::vector<mdl::Node*>{&map.worldNode()}))
        {
          for (const auto* issue : node->issues(validators))
          {
            if (!issue->hidden() && total++ < limit)
            {
              issues.append(QJsonObject{
                {"node", describe(map, *node)},
                {"issue", qs(issue->description())},
              });
            }
          }
        }
        return jsonResult({{"issues", issues}, {"total", total}});
      },
      Kind::ReadOnly,
    },
    {
      "render_view",
      "Draws a labelled orthographic plan of the map: brush outlines, point entities, "
      "group names and a coordinate grid. Selected objects are orange, brush entities "
      "blue. Use 'region' to frame an area and to cut away what is in front, e.g. a top "
      "view with max z below the ceiling shows the floor plan. Returns the image and how "
      "pixels map to world coordinates.",
      R"({"type":"object","properties":{
        "view":{"type":"string","enum":["top","front","side"],"description":"top looks down (right +x, up +y), front looks along +y (right +x, up +z), side looks along -x (right +y, up +z). Default top."},
        "region":{"$ref":"#/$defs/box"},
        "size":{"type":"integer","description":"Longest image side in pixels, 256-2048, default 1024"}}})",
      [](MapWindow& window, const Args& args) {
        const auto viewName = args["view"].toString("top");
        const auto view = std::ranges::find_if(
          Views, [&](const auto& candidate) { return viewName == candidate.name; });
        if (view == Views.end())
        {
          return errorResult("'view' must be top, front or side");
        }
        auto region = std::optional<vm::bbox3d>{};
        if (args.contains("region"))
        {
          region = toBBox(args["region"]);
          if (!region)
          {
            return errorResult("'region' must be {min:[x,y,z], max:[x,y,z]}");
          }
        }
        return renderView(
          window.document().map(),
          *view,
          region,
          std::clamp(args["size"].toInt(1024), 256, 2048));
      },
      Kind::ReadOnly,
    },
    {
      "list_materials",
      "Lists the materials (textures) available to the map, with their collection and "
      "size in pixels.",
      R"({"type":"object","properties":{
        "filter":{"type":"string","description":"Only names containing this text, ignoring case"},
        "limit":{"type":"integer","description":"Maximum number of materials, default 200"}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        const auto filter = args["filter"].toString();
        const auto limit = args["limit"].toInt(200);
        auto materials = QJsonArray{};
        auto total = 0;
        for (const auto* material : map.materialManager().materials())
        {
          const auto name = qs(material->name());
          if (!filter.isEmpty() && !name.contains(filter, Qt::CaseInsensitive))
          {
            continue;
          }
          if (total++ < limit)
          {
            auto entry =
              QJsonObject{{"name", name}, {"collection", qs(material->collectionName())}};
            if (const auto* texture = gl::getTexture(material))
            {
              entry["width"] = qsizetype(texture->width());
              entry["height"] = qsizetype(texture->height());
            }
            materials.append(entry);
          }
        }
        return jsonResult({{"total", total}, {"materials", materials}});
      },
      Kind::ReadOnly,
    },
    {
      "list_entity_definitions",
      "Lists the entity classes the game defines. With 'classname', returns that class "
      "in full: description, size, properties with their types, defaults, choices and "
      "spawnflags.",
      R"({"type":"object","properties":{
        "classname":{"type":"string","description":"Return the full definition of this class"},
        "filter":{"type":"string","description":"Only classnames containing this text, ignoring case"},
        "type":{"type":"string","enum":["point","brush"]},
        "limit":{"type":"integer","description":"Maximum number of classes, default 200"}}})",
      [](MapWindow& window, const Args& args) {
        auto& manager = window.document().map().entityDefinitionManager();
        if (args.contains("classname"))
        {
          const auto classname = args["classname"].toString();
          const auto* definition = manager.definition(classname.toStdString());
          return definition ? jsonResult(entityDefinitionDetails(*definition))
                            : errorResult("No entity definition for '" + classname + "'");
        }

        const auto filter = args["filter"].toString();
        const auto type = args["type"].toString();
        const auto limit = args["limit"].toInt(200);
        auto definitions = QJsonArray{};
        auto total = 0;
        for (const auto& definition : manager.definitions())
        {
          const auto name = qs(definition.name);
          const auto definitionType =
            mdl::getType(definition) == mdl::EntityDefinitionType::Point ? "point"
                                                                         : "brush";
          if (
            (!filter.isEmpty() && !name.contains(filter, Qt::CaseInsensitive))
            || (!type.isEmpty() && type != definitionType))
          {
            continue;
          }
          if (total++ < limit)
          {
            definitions.append(QJsonObject{
              {"classname", name},
              {"type", definitionType},
              {"description", qs(definition.description).section('\n', 0, 0).left(120)},
            });
          }
        }
        return jsonResult({{"total", total}, {"definitions", definitions}});
      },
      Kind::ReadOnly,
    },
    {
      "build_voids",
      "Builds rooms from their air space: give the inside of each room or "
      "corridor and this builds floor, ceiling and walls around it. Wall pieces butt "
      "together without overlapping. Voids in the same call that overlap or touch are "
      "connected (the wall between them is left out). Existing brushes are reused as "
      "walls rather than doubled, keeping the materials of faces that show in other "
      "rooms. A void must not overlap existing brushes unless "
      "'carve' is set, which cuts it out of them and opens it into the rooms behind "
      "(wall pieces that would fall inside the air of a group it carves into are left "
      "out). Each void becomes a group named after it. Inner faces get floor/ceiling/"
      "walls materials, outer faces 'outside'. 'fill' also fills each void with a brush "
      "entity, for games that mark open space or volumes with one. Only world brushes "
      "count as walls; brush entities such as doors, triggers and volumes are left "
      "alone. For outdoor areas, 'open' leaves sides of a void unbuilt, such as the top "
      "of a street under a skybox; games that need a sealed map want a sky material on "
      "the ceiling instead.",
      R"({"type":"object","required":["voids"],"properties":{
        "voids":{"type":"array","minItems":1,"maxItems":64,"items":{"type":"object","required":["min","max"],"properties":{
          "name":{"type":"string","description":"Group name, default room1, room2, ..."},
          "min":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},
          "max":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},
          "open":{"type":"array","items":{"type":"string","enum":["top","bottom","sides","+x","-x","+y","-y"]},"description":"Sides left without floor, ceiling or wall; sides means all four walls"}}}},
        "thickness":{"type":"number","description":"Wall thickness, default 16"},
        "carve":{"type":"boolean","description":"Cut the voids out of existing brushes they overlap and connect them to the rooms behind"},
        "fill":{"type":"object","required":["classname"],"properties":{
          "classname":{"type":"string","description":"A brush entity class"},
          "material":{"type":"string","description":"Default: the current material"}}},
        "materials":{"type":"object","properties":{
          "walls":{"type":"string","description":"Default: the current material"},
          "floor":{"type":"string","description":"Default: walls"},
          "ceiling":{"type":"string","description":"Default: walls"},
          "outside":{"type":"string","description":"Default: a caulk material if the game has one, else walls"}}}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        const auto voidArray = args["voids"].toArray();
        const auto thickness = args["thickness"].toDouble(16);
        if (voidArray.isEmpty() || voidArray.size() > 64 || thickness <= 0)
        {
          return errorResult("Need 1 to 64 'voids' and a positive 'thickness'");
        }

        auto names = QStringList{};
        auto voids = std::vector<vm::bbox3d>{};
        auto openSides = std::vector<std::array<bool, 6>>{};
        for (qsizetype i = 0; i < voidArray.size(); ++i)
        {
          const auto bounds = toBBox(voidArray[i]);
          if (!bounds || !hasVolume(*bounds))
          {
            return errorResult(
              QString{"voids[%1] needs 'min' and 'max' with min < max on every axis"}.arg(
                i));
          }
          if (!map.worldBounds().contains(bounds->expand(thickness)))
          {
            return errorResult(
              QString{"voids[%1] and its walls must lie inside the world bounds"}.arg(i));
          }
          auto open = std::array<bool, 6>{};
          for (const auto& side : voidArray[i]["open"].toArray())
          {
            const auto text = side.toString();
            const auto found = std::ranges::find_if(
              ShellSides, [&](const char* name) { return text == name; });
            if (text == "sides")
            {
              open[2] = open[3] = open[4] = open[5] = true;
            }
            else if (found != ShellSides.end())
            {
              open[size_t(found - ShellSides.begin())] = true;
            }
            else
            {
              return errorResult(QString{
                "voids[%1].open: '%2' is not top, bottom, sides, +x, -x, +y or -y"}
                                   .arg(i)
                                   .arg(text));
            }
          }
          openSides.push_back(open);
          voids.push_back(*bounds);
          const auto name = voidArray[i]["name"].toString();
          names.append(name.isEmpty() ? QString{"room%1"}.arg(i + 1) : name);
        }

        const auto materialArgs = args["materials"].toObject();
        auto materials = RoomMaterials{};
        materials.walls =
          materialArgs["walls"].toString(qs(map.currentMaterialName())).toStdString();
        materials.floor =
          materialArgs["floor"].toString(qs(materials.walls)).toStdString();
        materials.ceiling =
          materialArgs["ceiling"].toString(qs(materials.walls)).toStdString();
        materials.outside = materialArgs.contains("outside")
                              ? materialArgs["outside"].toString().toStdString()
                              : caulkMaterial(map).value_or(materials.walls);

        auto fill = Fill{};
        if (!readFill(map, args, fill))
        {
          return errorResult(FillError);
        }

        const auto builder = brushBuilder(map);
        auto errors = QStringList{};
        auto voidBrushes = std::vector<mdl::Brush>{};
        for (const auto& bounds : voids)
        {
          auto brush = unwrap(builder.createCuboid(bounds, materials.outside), errors);
          if (!brush)
          {
            return errorResult("Could not build: " + errors.join("; "));
          }
          voidBrushes.push_back(std::move(*brush));
        }
        auto voidPointers = std::vector<const mdl::Brush*>{};
        for (const auto& brush : voidBrushes)
        {
          voidPointers.push_back(&brush);
        }

        auto hits = std::vector<mdl::BrushNode*>{};
        for (auto* node : structuralBrushNodes(map))
        {
          if (std::ranges::any_of(voidBrushes, [&](const auto& brush) {
                return brushesOverlap(map, node->brush(), brush);
              }))
          {
            hits.push_back(node);
          }
        }
        const auto carve = args["carve"].toBool();
        if (!hits.empty() && !carve)
        {
          auto described = QStringList{};
          for (const auto* node : hits | std::views::take(5))
          {
            described.append(
              describe(map, *node) + " at " + boundsText(node->logicalBounds()));
          }
          return errorResult(
            QString{"The voids overlap %1 existing brushes (%2). Move them, or pass "
                    "carve:true to cut the voids out of those brushes."}
              .arg(hits.size())
              .arg(described.join(", ")));
        }

        // the groups being carved into, found before carving replaces their brushes
        auto carvedGroups = std::vector<const mdl::GroupNode*>{};
        for (const auto* node : hits)
        {
          for (const auto* parent = node->parent(); parent; parent = parent->parent())
          {
            if (const auto* group = dynamic_cast<const mdl::GroupNode*>(parent))
            {
              if (std::ranges::find(carvedGroups, group) == carvedGroups.end())
              {
                carvedGroups.push_back(group);
              }
              break;
            }
          }
        }

        // A piece inside the air of a room being carved into would seal the opening
        // again. Such a piece lies in that room's group and is walled in on all sides
        // by the brushes as they were before carving, which the new room's own pieces
        // don't count towards.
        // ponytail: walls are bounding boxes and any brush counts, so a piece in the
        // notch of an L-shaped group with rooms beyond it on every side is dropped too;
        // flood-fill the air if that matters.
        auto walls = std::vector<vm::bbox3d>{};
        for (const auto* node : structuralBrushNodes(map))
        {
          walls.push_back(node->logicalBounds());
        }
        const auto insideCarvedRoom = [&](const mdl::Brush& fragment) {
          return std::ranges::any_of(
                   carvedGroups,
                   [&](const auto* group) {
                     return group->logicalBounds().expand(0.01).contains(
                       fragment.bounds());
                   })
                 && enclosed(fragment.bounds().center(), walls);
        };

        auto transaction = mdl::Transaction{map, "Build Voids"};
        const auto fail = [&](const QString& message) {
          transaction.cancel();
          return errorResult(message);
        };
        mdl::deselectAll(map);
        if (!hits.empty())
        {
          carveBrushes(map, hits, voidPointers, materials.walls, errors);
        }

        // Existing faces that were hidden until now and face into a void get the inner
        // materials. A face that already shows in another room keeps its material, even
        // where part of it now faces into a void too, like a floor running under a door.
        // A face shows in a room if it faces into a group's bounds, as rooms are groups;
        // a room's outer faces face out of its bounds.
        // ponytail: bounds, not air, so a face looking into the notch of an L-shaped room
        // group counts as showing; test the voids' air if that matters.
        auto rooms = std::vector<vm::bbox3d>{};
        for (const auto* group : allGroupNodes(map))
        {
          rooms.push_back(group->logicalBounds());
        }
        const auto caulk = caulkMaterial(map);
        const auto hidden = [&](const mdl::BrushFace& face) {
          const auto front = faceFront(face);
          return face.materialName() == materials.outside || face.materialName() == caulk
                 || std::ranges::none_of(
                   rooms, [&](const auto& room) { return boxesOverlap(front, room); });
        };
        auto retextured = std::vector<std::pair<mdl::Node*, mdl::NodeContents>>{};
        for (auto* node : structuralBrushNodes(map))
        {
          if (!std::ranges::any_of(voids, [&](const auto& v) {
                return boxesOverlap(node->logicalBounds(), v.expand(1));
              }))
          {
            continue;
          }
          auto brush = node->brush();
          auto changed = false;
          for (auto& face : brush.faces())
          {
            const auto& material = roomMaterialFor(face, voids, materials);
            if (&material != &materials.outside && hidden(face))
            {
              face.setMaterialName(material);
              changed = true;
            }
          }
          if (changed)
          {
            retextured.emplace_back(node, mdl::NodeContents{std::move(brush)});
          }
        }
        if (!retextured.empty())
        {
          mdl::updateNodeContents(map, "Set Materials", std::move(retextured));
        }

        // existing brushes and earlier pieces are subtracted from each new piece
        auto subtrahends = voidPointers;
        for (const auto* node : structuralBrushNodes(map))
        {
          subtrahends.push_back(&node->brush());
        }
        auto shells = std::vector<std::deque<mdl::Brush>>(voids.size());
        for (size_t i = 0; i < voids.size(); ++i)
        {
          for (const auto& box : shellBoxes(voids[i], thickness, openSides[i]))
          {
            if (auto piece = unwrap(builder.createCuboid(box, materials.outside), errors))
            {
              for (auto& fragment :
                   subtractBrushes(map, *piece, subtrahends, materials.outside, errors))
              {
                if (insideCarvedRoom(fragment))
                {
                  continue;
                }
                for (auto& face : fragment.faces())
                {
                  face.setMaterialName(roomMaterialFor(face, voids, materials));
                }
                shells[i].push_back(std::move(fragment));
                subtrahends.push_back(&shells[i].back());
              }
            }
          }
        }

        if (!errors.isEmpty())
        {
          return fail("Could not build: " + errors.join("; "));
        }

        auto groups = std::vector<mdl::Node*>{};
        auto report = QJsonArray{};
        for (size_t i = 0; i < voids.size(); ++i)
        {
          auto nodes = std::vector<std::unique_ptr<mdl::Node>>{};
          for (auto& brush : shells[i])
          {
            nodes.push_back(std::make_unique<mdl::BrushNode>(std::move(brush)));
          }
          const auto count = qsizetype(nodes.size());
          auto added = mdl::addNodes(map, mdl::parentForNodes(map), std::move(nodes));
          if (fill.definition)
          {
            auto* entity = addFill(map, voids[i], fill);
            if (!entity)
            {
              return fail("Could not fill '" + names[qsizetype(i)] + "'");
            }
            added.push_back(entity);
          }
          if (!added.empty())
          {
            mdl::selectNodes(map, added);
            if (
              auto* group =
                mdl::groupSelectedNodes(map, names[qsizetype(i)].toStdString()))
            {
              groups.push_back(group);
            }
            mdl::deselectAll(map);
          }
          report.append(QJsonObject{
            {"name", names[qsizetype(i)]},
            {"void", toJson(voids[i])},
            {"brushes", count},
          });
        }
        mdl::selectNodes(map, groups);
        if (!transaction.commit())
        {
          return errorResult(CommitError);
        }
        return jsonResult({{"voids", report}, {"carved", qsizetype(hits.size())}});
      },
    },
    {
      "carve_opening",
      "Cuts a box-shaped hole through every world brush it overlaps, including brushes "
      "in groups: a doorway or window through a wall, or a passage between rooms built "
      "separately. Brush entities are left alone. The new faces of the cut use "
      "'material' (default: the current material). 'fill' also fills the opening with "
      "a brush entity, as build_voids does for rooms.",
      R"({"type":"object","required":["min","max"],"properties":{
        "min":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},
        "max":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},
        "material":{"type":"string"},
        "fill":{"type":"object","required":["classname"],"properties":{
          "classname":{"type":"string","description":"A brush entity class"},
          "material":{"type":"string","description":"Default: the current material"}}}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        const auto bounds = toBBox(args);
        if (!bounds || !hasVolume(*bounds))
        {
          return errorResult(
            "'min' and 'max' must be [x,y,z] with min < max on every axis");
        }
        auto fill = Fill{};
        if (!readFill(map, args, fill))
        {
          return errorResult(FillError);
        }
        const auto material =
          args["material"].toString(qs(map.currentMaterialName())).toStdString();
        auto errors = QStringList{};
        const auto cutter =
          unwrap(brushBuilder(map).createCuboid(*bounds, material), errors);
        if (!cutter)
        {
          return errorResult("Could not carve: " + errors.join("; "));
        }

        auto hits = std::vector<mdl::BrushNode*>{};
        std::ranges::copy_if(
          structuralBrushNodes(map), std::back_inserter(hits), [&](auto* node) {
            return brushesOverlap(map, node->brush(), *cutter);
          });
        if (hits.empty())
        {
          return errorResult("No brush overlaps that box");
        }

        auto transaction = mdl::Transaction{map, "Carve Opening"};
        mdl::deselectAll(map);
        carveBrushes(map, hits, {&*cutter}, material, errors);
        if (!errors.isEmpty())
        {
          transaction.cancel();
          return errorResult("Could not carve: " + errors.join("; "));
        }
        if (fill.definition && !addFill(map, *bounds, fill))
        {
          transaction.cancel();
          return errorResult("Could not fill the opening");
        }
        return transaction.commit() ? jsonResult({{"cut", qsizetype(hits.size())}})
                                    : errorResult(CommitError);
      },
    },
    {
      "move_opening",
      "Moves an opening through a wall by 'by': a doorway or window, or the gap where a "
      "room or passage meets the wall. The wall closes where the opening was, in the "
      "wall's own materials, and opens where the opening goes; what lies wholly inside "
      "the opening's box, such as a door or a fill entity, moves with it. 'min'/'max' is "
      "the opening's box through the wall, as given to carve_opening. The wall is the "
      "world brushes touching the box that span its thinnest side; only the wall's own "
      "groups are cut, and brushes reaching into the box, like the end of a passage, "
      "are left alone. To move a room or passage, move its group and what's in it "
      "first, then move the openings in the walls it meets.",
      R"({"type":"object","required":["min","max","by"],"properties":{
        "min":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},
        "max":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},
        "by":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        const auto old = toBBox(args);
        const auto by = toVec3(args["by"]);
        if (!old || !hasVolume(*old) || !by || *by == vm::vec3d{0, 0, 0})
        {
          return errorResult(
            "Need 'min' and 'max' with min < max on every axis and a non-zero 'by'");
        }
        const auto moved = vm::bbox3d{old->min + *by, old->max + *by};
        const auto world = structuralBrushNodes(map);

        // the wall: brushes that touch the opening without reaching into it
        const auto touches = [](const vm::bbox3d& a, const vm::bbox3d& b) {
          constexpr auto epsilon = 0.01;
          for (size_t i = 0; i < 3; ++i)
          {
            if (a.min[i] > b.max[i] + epsilon || b.min[i] > a.max[i] + epsilon)
            {
              return false;
            }
          }
          return true;
        };
        auto errors = QStringList{};
        const auto builder = brushBuilder(map);
        auto probeBrush = unwrap(builder.createCuboid(*old, ""), errors);
        if (!probeBrush)
        {
          return errorResult("Could not move the opening: " + errors.join("; "));
        }
        // wall brushes also span the opening's thickness (its thinnest side), unlike the
        // end of a passage that only butts against it
        const auto size = old->size();
        const auto thickness = size.x() <= size.y() && size.x() <= size.z() ? size_t(0)
                               : size.y() <= size.z()                       ? size_t(1)
                                                                            : size_t(2);
        auto around = std::vector<mdl::BrushNode*>{};
        std::ranges::copy_if(world, std::back_inserter(around), [&](auto* node) {
          const auto& bounds = node->logicalBounds();
          return touches(*old, bounds)
                 && bounds.min[thickness] <= old->min[thickness] + 0.01
                 && bounds.max[thickness] >= old->max[thickness] - 0.01
                 && !brushesOverlap(map, node->brush(), *probeBrush);
        });
        if (around.empty())
        {
          return errorResult(
            "No wall around that box; give the opening's box through the wall, as thick "
            "as the wall");
        }

        // the opening's sides look like the wall's faces that face into it
        auto jamb = map.currentMaterialName();
        for (const auto& face : probeBrush->faces())
        {
          for (const auto* node : around)
          {
            if (const auto i = node->brush().findFace(face.boundary().flip()))
            {
              jamb = node->brush().face(*i).materialName();
            }
          }
        }
        const auto oldBrush = unwrap(builder.createCuboid(*old, jamb), errors);
        const auto newBrush = unwrap(builder.createCuboid(moved, jamb), errors);
        if (!oldBrush || !newBrush)
        {
          return errorResult("Could not move the opening: " + errors.join("; "));
        }

        // where the opening goes, the wall's own brushes are cut; brushes in the opening
        // now, like the end of a passage that moved there first, are not the wall
        auto parents = std::set<mdl::Node*>{};
        for (const auto* node : around)
        {
          parents.insert(node->parent());
        }
        auto cut = std::vector<mdl::BrushNode*>{};
        std::ranges::copy_if(world, std::back_inserter(cut), [&](auto* node) {
          return parents.contains(node->parent())
                 && brushesOverlap(map, node->brush(), *newBrush)
                 && !brushesOverlap(map, node->brush(), *oldBrush);
        });

        // where the opening was, the wall closes around whatever is there now, and each
        // face of the patch looks like the wall face in the same plane
        auto subtrahends = std::vector<const mdl::Brush*>{&*newBrush};
        for (const auto* node : world)
        {
          if (brushesOverlap(map, node->brush(), *oldBrush))
          {
            subtrahends.push_back(&node->brush());
          }
        }
        auto patch = std::vector<std::unique_ptr<mdl::Node>>{};
        for (auto& brush : subtractBrushes(map, *oldBrush, subtrahends, jamb, errors))
        {
          for (auto& face : brush.faces())
          {
            for (auto* node : around)
            {
              if (const auto i = node->brush().findFace(face.boundary()))
              {
                face.copyAttributes(node->brush().face(*i));
                break;
              }
            }
          }
          patch.push_back(std::make_unique<mdl::BrushNode>(std::move(brush)));
        }
        // the patch goes where most of the wall's brushes are
        auto* patchParent = around.front()->parent();
        auto most = std::ptrdiff_t{0};
        for (const auto* node : around)
        {
          const auto count = std::ranges::count_if(
            around, [&](const auto* other) { return other->parent() == node->parent(); });
          if (count > most)
          {
            most = count;
            patchParent = node->parent();
          }
        }

        // what is inside the opening moves with it
        auto updates = std::vector<std::pair<mdl::Node*, mdl::NodeContents>>{};
        for (auto* node : pointEntityNodes(map))
        {
          if (old->contains(occupiedBounds(*node)))
          {
            auto entity = node->entity();
            entity.setOrigin(entity.origin() + *by);
            updates.emplace_back(node, mdl::NodeContents{std::move(entity)});
          }
        }
        for (auto* node : allBrushNodes(map))
        {
          if (node->entity() != &map.worldNode() && old->contains(node->logicalBounds()))
          {
            auto brush = node->brush();
            if (!brush.transform(map.worldBounds(), vm::translation_matrix(*by), false))
            {
              return errorResult("Could not move " + describe(map, *node));
            }
            updates.emplace_back(node, mdl::NodeContents{std::move(brush)});
          }
        }
        const auto movedCount = qsizetype(updates.size());
        const auto patchCount = qsizetype(patch.size());

        auto transaction = mdl::Transaction{map, "Move Opening"};
        mdl::deselectAll(map);
        if (!updates.empty() && !mdl::updateNodeContents(map, "Move", std::move(updates)))
        {
          transaction.cancel();
          return errorResult("Could not move what is in the opening");
        }
        if (!patch.empty() && mdl::addNodes(map, *patchParent, std::move(patch)).empty())
        {
          transaction.cancel();
          return errorResult("Could not close the wall");
        }
        carveBrushes(map, cut, {&*newBrush}, jamb, errors);
        if (!errors.isEmpty())
        {
          transaction.cancel();
          return errorResult("Could not move the opening: " + errors.join("; "));
        }
        return transaction.commit() ? jsonResult({
                                        {"closedWith", patchCount},
                                        {"cut", qsizetype(cut.size())},
                                        {"movedWithIt", movedCount},
                                      })
                                    : errorResult(CommitError);
      },
    },
    {
      "create_shape",
      "Creates a shape from brushes and selects it. Stairs and ramp run from 'from' (the "
      "floor point at the foot, centre of the bottom edge) to 'to' (the top, centre of "
      "the top edge); they must differ in height and along exactly one of x or y. Other "
      "shapes fill the box 'min'/'max' around 'axis': cylinder, cone, sphere, pipe "
      "(hollow cylinder) and arch (half pipe rising in the box, 'axis' is the passage "
      "direction; 'spandrels' fills the corners above it to make a doorway block). "
      "Without 'sides', round shapes keep every vertex on whole units when the box's "
      "sizes across the axis are multiples of 8 (12 sides), 32 (24) or 128 (48); "
      "otherwise they get 16 sides with off-grid vertices. Cutting through round "
      "brushes, such as carving "
      "an opening, also leaves off-grid vertices.",
      R"({"type":"object","required":["type"],"properties":{
        "type":{"type":"string","enum":["stairs","ramp","cylinder","cone","sphere","pipe","arch"]},
        "from":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},
        "to":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},
        "width":{"type":"number","description":"Stairs and ramp width"},
        "step_height":{"type":"number","description":"Target step height, default 16; the step count is rounded so steps are even"},
        "min":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},
        "max":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},
        "axis":{"type":"string","enum":["x","y","z"],"description":"Default z"},
        "sides":{"type":"integer","description":"Sides of round shapes, 3-64; giving it leaves vertices off the grid"},
        "thickness":{"type":"number","description":"Pipe and arch wall thickness, default 16"},
        "spandrels":{"type":"boolean"},
        "material":{"$ref":"#/$defs/material"}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        const auto type = args["type"].toString();
        const auto materials =
          readFaceMaterials(args["material"], map.currentMaterialName());
        if (!materials)
        {
          return errorResult(MaterialError);
        }
        const auto material = defaultMaterial(*materials);
        const auto builder = brushBuilder(map);
        auto errors = QStringList{};
        auto brushes = std::vector<mdl::Brush>{};
        const auto addOne = [&](Result<mdl::Brush> result) {
          if (auto brush = unwrap(std::move(result), errors))
          {
            brushes.push_back(std::move(*brush));
          }
        };
        const auto addMany = [&](Result<std::vector<mdl::Brush>> result) {
          if (auto many = unwrap(std::move(result), errors))
          {
            std::ranges::move(*many, std::back_inserter(brushes));
          }
        };

        if (type == "stairs" || type == "ramp")
        {
          auto from = toVec3(args["from"]);
          auto to = toVec3(args["to"]);
          const auto width = args["width"].toDouble();
          if (!from || !to || width <= 0)
          {
            return errorResult("Needs 'from' and 'to' as [x,y,z] and a positive 'width'");
          }
          if (from->z() > to->z())
          {
            std::swap(*from, *to);
          }
          const auto delta = *to - *from;
          const auto along =
            std::abs(delta.x()) >= std::abs(delta.y()) ? size_t{0} : size_t{1};
          const auto across = 1 - along;
          if (delta[across] != 0 || delta[along] == 0 || delta.z() == 0)
          {
            return errorResult(
              "'from' and 'to' must differ in height and along exactly one of x or y");
          }
          // a point a fraction of the way along the run, on one side, at a height
          const auto point = [&](const double f, const double side, const double z) {
            auto p = *from;
            p[along] += f * delta[along];
            p[across] += side * width / 2;
            p[2] = z;
            return p;
          };

          if (type == "ramp")
          {
            addOne(builder.createBrush(
              std::vector<vm::vec3d>{
                point(0, -1, from->z()),
                point(0, 1, from->z()),
                point(1, -1, from->z()),
                point(1, 1, from->z()),
                point(1, -1, to->z()),
                point(1, 1, to->z())},
              material));
          }
          else
          {
            const auto stepHeight = args["step_height"].toDouble(16);
            if (stepHeight <= 0)
            {
              return errorResult("'step_height' must be positive");
            }
            const auto stepCount = std::round(delta.z() / stepHeight);
            if (stepCount > 256)
            {
              return errorResult("That makes more than 256 steps; raise 'step_height'");
            }
            const auto steps = std::max(1, int(stepCount));
            // Inner step edges are rounded to whole units so that a run or rise that
            // doesn't divide evenly still gives steps with integer vertices.
            const auto edge = [&](const int i, const double start, const double length) {
              const auto value = start + length * i / steps;
              return i == 0 || i == steps ? value : std::round(value);
            };
            for (auto i = 0; i < steps; ++i)
            {
              auto a = point(0, -1, from->z());
              auto b = point(0, 1, edge(i + 1, from->z(), delta.z()));
              a[along] = edge(i, (*from)[along], delta[along]);
              b[along] = edge(i + 1, (*from)[along], delta[along]);
              addOne(
                builder.createCuboid(vm::bbox3d{vm::min(a, b), vm::max(a, b)}, material));
            }
          }
        }
        else
        {
          const auto bounds = toBBox(args);
          if (!bounds || !hasVolume(*bounds))
          {
            return errorResult("Needs 'min' and 'max' with min < max on every axis");
          }
          const auto axisName = args["axis"].toString("z");
          if (axisName != "x" && axisName != "y" && axisName != "z")
          {
            return errorResult("'axis' must be x, y or z");
          }
          const auto axis = axisName == "x"   ? vm::axis::x
                            : axisName == "y" ? vm::axis::y
                                              : vm::axis::z;
          const auto sides = args["sides"].toInt(16);
          const auto thickness = args["thickness"].toDouble(16);
          if (sides < 3 || sides > 64 || thickness <= 0)
          {
            return errorResult("'sides' must be 3-64 and 'thickness' positive");
          }
          if (!std::set<QString>{"cylinder", "cone", "sphere", "pipe", "arch"}.contains(
                type))
          {
            return errorResult("Unknown shape type: " + type);
          }
          const auto build = [&](const mdl::CircleShape& circle) {
            brushes.clear();
            errors.clear();
            if (type == "cylinder")
            {
              addOne(builder.createCylinder(*bounds, circle, axis, material));
            }
            else if (type == "cone")
            {
              addOne(builder.createCone(*bounds, circle, axis, material));
            }
            else if (type == "sphere")
            {
              addOne(builder.createUvSphere(
                *bounds, circle, size_t(std::max(2, sides / 2)), axis, material));
            }
            else if (type == "pipe")
            {
              addMany(
                builder.createHollowCylinder(*bounds, thickness, circle, axis, material));
            }
            else
            {
              addMany(builder.createArch(*bounds, thickness, circle, axis, material));
              if (args["spandrels"].toBool())
              {
                addMany(builder.createSpandrelForArch(
                  *bounds, thickness, circle, axis, material));
              }
            }
          };
          const auto onGrid = [&] {
            return std::ranges::all_of(brushes, [](const auto& brush) {
              return std::ranges::all_of(brush.vertexPositions(), [](const auto& v) {
                return vm::is_equal(v, vm::round(v), 0.001);
              });
            });
          };
          // Without 'sides', use the editor's scalable circles, which keep vertices on
          // whole units when the box allows it (off-grid vertices are problems, and
          // cutting through them makes more), with as many sides as still do.
          auto built = false;
          if (!args.contains("sides"))
          {
            for (const auto precision : {size_t{2}, size_t{1}, size_t{0}})
            {
              build(mdl::ScalableCircle{precision});
              if (errors.isEmpty() && !brushes.empty() && onGrid())
              {
                built = true;
                break;
              }
            }
          }
          if (!built)
          {
            build(mdl::EdgeAlignedCircle{size_t(sides)});
          }
        }

        if (!errors.isEmpty() || brushes.empty())
        {
          return errorResult("Could not create " + type + ": " + errors.join("; "));
        }
        for (auto& brush : brushes)
        {
          applyFaceMaterials(brush, *materials);
        }
        return addBrushes(map, std::move(brushes), ("Create " + type).toStdString());
      },
      Kind::Additive,
    },
    {
      "create_brush_from_points",
      "Creates one convex brush from the convex hull of the given points (at least 4, "
      "not all on one plane) and selects it. Use for wedges, slopes and other shapes "
      "that boxes and create_shape don't cover.",
      R"({"type":"object","required":["points"],"properties":{
        "points":{"type":"array","minItems":4,"items":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3}},
        "material":{"$ref":"#/$defs/material"}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        const auto materials =
          readFaceMaterials(args["material"], map.currentMaterialName());
        if (!materials)
        {
          return errorResult(MaterialError);
        }
        auto points = std::vector<vm::vec3d>{};
        for (const auto& value : args["points"].toArray())
        {
          const auto point = toVec3(value);
          if (!point)
          {
            return errorResult("Every point must be [x,y,z]");
          }
          points.push_back(*point);
        }
        if (points.size() < 4)
        {
          return errorResult("Need at least 4 points");
        }

        auto errors = QStringList{};
        auto brush = unwrap(
          brushBuilder(map).createBrush(points, defaultMaterial(*materials)), errors);
        if (!brush)
        {
          return errorResult("Could not create brush: " + errors.join("; "));
        }
        applyFaceMaterials(*brush, *materials);
        auto brushes = std::vector<mdl::Brush>{};
        brushes.push_back(std::move(*brush));
        return addBrushes(map, std::move(brushes), "Create Brush");
      },
      Kind::Additive,
    },
    {
      "set_face_materials",
      "Sets materials by face direction on the selected brushes, including brushes in "
      "selected groups. Each face counts as the axis closest to its normal, so slopes up "
      "to 45 degrees are top or bottom. Keys: top, bottom, +x, -x, +y, -y, sides (all "
      "four horizontal directions) and default (any face no other key matches); the "
      "most specific key wins and unmatched faces keep their material.",
      R"({"type":"object","required":["materials"],"properties":{
        "materials":{"type":"object","properties":{
          "top":{"type":"string"},"bottom":{"type":"string"},"sides":{"type":"string"},
          "+x":{"type":"string"},"-x":{"type":"string"},"+y":{"type":"string"},"-y":{"type":"string"},
          "default":{"type":"string"}}}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        const auto materials = readFaceMaterials(args["materials"], "");
        if (!materials || !args["materials"].isObject() || materials->empty())
        {
          return errorResult(
            "'materials' must be {top|bottom|sides|+x|-x|+y|-y|default: name}");
        }
        const auto& nodes = map.selection().allBrushes();
        if (nodes.empty())
        {
          return errorResult("No brushes selected");
        }
        auto updates = std::vector<std::pair<mdl::Node*, mdl::NodeContents>>{};
        for (auto* node : nodes)
        {
          auto brush = node->brush();
          applyFaceMaterials(brush, *materials);
          updates.emplace_back(node, mdl::NodeContents{std::move(brush)});
        }
        return boolResult(
          mdl::updateNodeContents(map, "Set Face Materials", std::move(updates)),
          "Could not set materials");
      },
    },
    {
      "group_selection",
      "Groups the selected objects under a name. Groups are saved in the map and label "
      "parts such as rooms; select one with select mode 'group'. Clicking a group "
      "selects all of it; select with 'inside' to pick single brushes in it.",
      R"({"type":"object","required":["name"],"properties":{"name":{"type":"string"}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        const auto name = args["name"].toString();
        if (name.isEmpty() || !map.selection().hasNodes())
        {
          return errorResult("Need a 'name' and a selection");
        }
        return mdl::groupSelectedNodes(map, name.toStdString())
                 ? jsonResult(selectionInfo(map))
                 : errorResult("Could not group the selection");
      },
      Kind::Additive,
    },
    {
      "ungroup_selection",
      "Dissolves the selected groups, keeping their contents.",
      R"({"type":"object","properties":{}})",
      [](MapWindow& window, const Args&) {
        auto& map = window.document().map();
        if (!map.selection().hasGroups())
        {
          return errorResult("No groups selected");
        }
        mdl::ungroupSelectedNodes(map);
        return jsonResult(selectionInfo(map));
      },
    },
    {
      "open_group",
      "Opens a group by name so that select can pick single brushes and entities inside "
      "it. Only the open group's contents can be selected until close_group.",
      R"({"type":"object","required":["name"],"properties":{"name":{"type":"string"}}})",
      [](MapWindow& window, const Args& args) {
        auto& map = window.document().map();
        const auto name = args["name"].toString().toStdString();
        const auto groups = allGroupNodes(map);
        const auto it = std::ranges::find_if(
          groups, [&](const auto* group) { return group->group().name() == name; });
        if (it == groups.end())
        {
          return errorResult("No group named '" + qs(name) + "'");
        }
        // groups open one level at a time, starting outside any open group
        if ((*it)->containingGroup() != map.editorContext().currentGroup())
        {
          return errorResult(
            "'" + qs(name)
            + "' is not directly inside the open group (or the top level if none is "
              "open); close or open groups to get there first");
        }
        mdl::openGroup(map, **it);
        return textResult("ok");
      },
      Kind::Additive,
    },
    {
      "close_group",
      "Closes the open group.",
      R"({"type":"object","properties":{}})",
      [](MapWindow& window, const Args&) {
        auto& map = window.document().map();
        if (!map.editorContext().currentGroup())
        {
          return errorResult("No group is open");
        }
        mdl::closeGroup(map);
        return textResult("ok");
      },
      Kind::Additive,
    },
    {
      "batch",
      "Runs several tool calls in order as one undo step. If any call fails, everything "
      "the batch did is undone. Returns each call's text result, followed by the images "
      "of calls that return one. undo, redo, save and batch cannot be used inside.",
      R"({"type":"object","required":["calls"],"properties":{
        "calls":{"type":"array","minItems":1,"items":{"type":"object","required":["name"],"properties":{
          "name":{"type":"string"},
          "arguments":{"type":"object"}}}}}})",
      [](MapWindow& window, const Args& args) {
        static const auto excluded = QStringList{"batch", "undo", "redo", "save"};
        const auto calls = args["calls"].toArray();
        if (calls.isEmpty())
        {
          return errorResult("'calls' must not be empty");
        }

        auto transaction = mdl::Transaction{window.document().map(), "Batch"};
        auto results = QJsonArray{};
        auto images = QJsonArray{};
        for (qsizetype i = 0; i < calls.size(); ++i)
        {
          // clients may give the name they know the tool by, such as mcp__server__tool
          auto name = calls[i]["name"].toString();
          if (const auto prefix = name.lastIndexOf("__"); prefix >= 0)
          {
            name = name.mid(prefix + 2);
          }
          const auto* tool = findTool(name);
          if (!tool)
          {
            transaction.cancel();
            return errorResult(QString{"calls[%1]: no tool named '%2'"}.arg(i).arg(name));
          }
          if (excluded.contains(name))
          {
            transaction.cancel();
            return errorResult(
              QString{"calls[%1]: '%2' cannot be used in a batch"}.arg(i).arg(name));
          }
          const auto arguments = calls[i]["arguments"].toObject();
          if (const auto error = unknownArgumentError(*tool, arguments); !error.isEmpty())
          {
            transaction.cancel();
            return errorResult(QString{"calls[%1]: %2"}.arg(i).arg(error));
          }
          const auto result = tool->call(window, arguments);
          if (result["isError"].toBool())
          {
            transaction.cancel();
            return errorResult(
              QString{"calls[%1] (%2) failed and nothing was changed: %3"}
                .arg(i)
                .arg(name)
                .arg(firstText(result)));
          }
          results.append(firstText(result));
          for (const auto& content : result["content"].toArray())
          {
            if (content.toObject()["type"] == "image")
            {
              images.append(content);
            }
          }
        }
        if (!transaction.commit())
        {
          return errorResult(CommitError);
        }
        auto result = jsonResult({{"results", results}});
        auto content = result["content"].toArray();
        for (const auto& image : images)
        {
          content.append(image);
        }
        result["content"] = content;
        return result;
      },
    },
  };
  return tools;
}

const Tool* findTool(const QString& name)
{
  const auto it =
    std::ranges::find_if(tools(), [&](const auto& tool) { return name == tool.name; });
  return it != tools().end() ? &*it : nullptr;
}

/** Adds the definitions that schemas reference as #/$defs/... */
QJsonObject withDefs(QJsonObject schema)
{
  static const auto vec3 = QJsonObject{
    {"type", "array"},
    {"items", QJsonObject{{"type", "number"}}},
    {"minItems", 3},
    {"maxItems", 3},
  };
  schema["$defs"] = QJsonObject{
    {"box",
     QJsonObject{
       {"type", "object"},
       {"required", QJsonArray{"min", "max"}},
       {"properties", QJsonObject{{"min", vec3}, {"max", vec3}}},
     }},
    {"material",
     QJsonObject{
       {"type", QJsonArray{"string", "object"}},
       {"description",
        "A material name, or names by face direction: "
        "{top, bottom, sides, +x, -x, +y, -y, default}"},
     }},
  };
  return schema;
}

/** Where below 'schema' an argument named 'key' is taken, such as voids[], or nothing. */
std::optional<QString> argumentPlace(
  QJsonObject schema, const QJsonObject& defs, const QString& key, const QString& path)
{
  if (const auto ref = schema["$ref"].toString(); ref.startsWith("#/$defs/"))
  {
    schema = defs[ref.mid(8)].toObject();
  }
  if (schema.contains("items"))
  {
    return argumentPlace(schema["items"].toObject(), defs, key, path + "[]");
  }
  const auto properties = schema["properties"].toObject();
  if (properties.contains(key) && !path.isEmpty())
  {
    return path;
  }
  for (auto it = properties.begin(); it != properties.end(); ++it)
  {
    const auto place = argumentPlace(
      it.value().toObject(),
      defs,
      key,
      path.isEmpty() ? it.key() : path + "." + it.key());
    if (place)
    {
      return place;
    }
  }
  return std::nullopt;
}

/**
 * Finds the first argument that the schema doesn't know, so that a misplaced one (such as
 * a room's field given to the whole call) is an error instead of being ignored.
 */
QString unknownArgument(
  const QJsonValue& value,
  QJsonObject schema,
  const QJsonObject& defs,
  const QString& path)
{
  if (const auto ref = schema["$ref"].toString(); ref.startsWith("#/$defs/"))
  {
    schema = defs[ref.mid(8)].toObject();
  }
  if (value.isArray() && schema.contains("items"))
  {
    const auto items = value.toArray();
    for (qsizetype i = 0; i < items.size(); ++i)
    {
      const auto found = unknownArgument(
        items[i], schema["items"].toObject(), defs, QString{"%1[%2]"}.arg(path).arg(i));
      if (!found.isEmpty())
      {
        return found;
      }
    }
  }
  else if (value.isObject() && schema.contains("properties"))
  {
    const auto properties = schema["properties"].toObject();
    const auto object = value.toObject();
    for (auto it = object.begin(); it != object.end(); ++it)
    {
      const auto name = path.isEmpty() ? it.key() : path + "." + it.key();
      if (!properties.contains(it.key()))
      {
        auto error =
          QString{"unknown argument '%1'; the arguments there are %2"}.arg(name).arg(
            properties.keys().join(", "));
        if (const auto place = argumentPlace(schema, defs, it.key(), path))
        {
          error += QString{"; '%1' goes in %2"}.arg(it.key()).arg(*place);
        }
        return error;
      }
      const auto found =
        unknownArgument(it.value(), properties[it.key()].toObject(), defs, name);
      if (!found.isEmpty())
      {
        return found;
      }
    }
  }
  return {};
}

QString unknownArgumentError(const Tool& tool, const Args& args)
{
  const auto schema = withDefs(QJsonDocument::fromJson(tool.inputSchema).object());
  const auto found = unknownArgument(args, schema, schema["$defs"].toObject(), {});
  return found.isEmpty() ? QString{} : QString{"%1: %2"}.arg(tool.name).arg(found);
}

QJsonArray toolList()
{
  auto result = QJsonArray{};
  for (const auto& tool : tools())
  {
    result.append(QJsonObject{
      {"name", tool.name},
      {"description", tool.description},
      {"inputSchema", withDefs(QJsonDocument::fromJson(tool.inputSchema).object())},
      {"annotations",
       QJsonObject{
         {"readOnlyHint", tool.kind == Kind::ReadOnly},
         {"destructiveHint", tool.kind == Kind::Destructive},
       }},
    });
  }
  return result;
}

/**
 * Models load in the background, and entities are only measured by their models once
 * those are in. This lets the editor's resource timer run for a moment, without user
 * input, so that models an edit just started using are loaded.
 */
void waitForResources(mdl::Map& map)
{
  constexpr auto timeoutMs = 2000;
  auto timer = QElapsedTimer{};
  timer.start();
  while (map.resourceManager().needsProcessing() && timer.elapsed() < timeoutMs)
  {
    QApplication::processEvents(
      QEventLoop::ExcludeUserInputEvents | QEventLoop::WaitForMoreEvents);
  }
}

QJsonObject callTool(AppController& appController, const QJsonObject& params)
{
  // Waiting for resources runs the event loop, which may deliver another request.
  static auto calling = false;
  if (calling)
  {
    return errorResult("Another tool call is still running; try again shortly");
  }
  calling = true;
  const auto done = qScopeGuard([] { calling = false; });

  const auto name = params["name"].toString();
  const auto* tool = findTool(name);
  if (!tool)
  {
    return errorResult("Unknown tool: " + name);
  }

  auto* window = appController.mapWindowManager().topMapWindow();
  if (!window)
  {
    return errorResult("No map is open in TrenchBroom");
  }

  // Requests are handled from the event loop, which also runs while the user drags with a
  // tool (an open transaction) or a modal dialog is up. Editing then would nest into the
  // user's transaction (and be lost if it is cancelled) or trip undo's preconditions.
  if (
    tool->kind != Kind::ReadOnly
    && (window->document().map().isTransactionActive() || QApplication::activeModalWidget()))
  {
    return errorResult(
      "TrenchBroom is busy (the user is dragging or a dialog is open); try again "
      "shortly");
  }

  const auto arguments = params["arguments"].toObject();
  if (const auto error = unknownArgumentError(*tool, arguments); !error.isEmpty())
  {
    return errorResult(error);
  }

  try
  {
    auto& map = window->document().map();
    if (tool->kind == Kind::ReadOnly)
    {
      waitForResources(map);
      return tool->call(*window, arguments);
    }
    const auto changed = ChangedNodes{map};
    auto result = tool->call(*window, arguments);
    if (result["isError"].toBool())
    {
      return result;
    }
    waitForResources(map);
    // capped so that a broken map doesn't flood the reply
    constexpr auto maxProblems = 20;
    const auto capped = [&](QStringList list) {
      const auto total = list.size();
      list = list.mid(0, maxProblems);
      if (total > maxProblems)
      {
        list.append(QString{"... and %1 more"}.arg(total - maxProblems));
      }
      return QJsonArray::fromStringList(list);
    };
    const auto [problems, notes] = changed.newProblems(map);
    auto report = QJsonObject{};
    if (!problems.isEmpty())
    {
      report["problems"] = capped(problems);
    }
    if (!notes.isEmpty())
    {
      report["notes"] = capped(notes);
    }
    if (!report.isEmpty())
    {
      auto content = result["content"].toArray();
      content.append(jsonContent(report));
      result["content"] = content;
    }
    return result;
  }
  catch (const std::exception& e)
  {
    return errorResult(QString{"Tool failed: "} + e.what());
  }
}

// JSON-RPC

QHttpServerResponse rpcResult(const QJsonValue& id, const QJsonObject& result)
{
  return QJsonObject{{"jsonrpc", "2.0"}, {"id", id}, {"result", result}};
}

QHttpServerResponse rpcError(
  const QJsonValue& id,
  const int code,
  const QString& message,
  const StatusCode status = StatusCode::Ok)
{
  return {
    QJsonObject{
      {"jsonrpc", "2.0"},
      {"id", id},
      {"error", QJsonObject{{"code", code}, {"message", message}}},
    },
    status};
}

/**
 * Browsers always send Origin, so this rejects web pages trying to reach the server via
 * DNS rebinding. Non-browser clients such as Claude Code send no Origin.
 */
bool isAllowedOrigin(const QByteArray& origin)
{
  if (origin.isEmpty())
  {
    return true;
  }
  const auto host = QUrl{QString::fromUtf8(origin)}.host();
  return host == "localhost" || host == "127.0.0.1" || host == "::1";
}

} // namespace

McpServer::McpServer(AppController& appController, QObject* parent)
  : QObject{parent}
  , m_appController{appController}
{
  m_notifierConnection +=
    PreferenceManager::instance().preferenceDidChangeNotifier.connect(
      [&](const std::filesystem::path& path) {
        if (
          path == Preferences::McpServerEnabled.path
          || path == Preferences::McpServerPort.path)
        {
          updateFromPreferences();
        }
      });
  updateFromPreferences();
}

void McpServer::updateFromPreferences()
{
  const auto enabled = pref(Preferences::McpServerEnabled);
  const auto port = pref(Preferences::McpServerPort);

  if (m_httpServer && (!enabled || port != m_port))
  {
    delete m_httpServer;
    m_httpServer = nullptr;
  }
  if (!enabled)
  {
    setStatus(tr("Off"));
    return;
  }
  if (m_httpServer)
  {
    return;
  }

  if (port < 1 || port > 65535)
  {
    setStatus(tr("Invalid port %1").arg(port));
    return;
  }

  auto* httpServer = new QHttpServer{this};
  httpServer->route(
    "/mcp", QHttpServerRequest::Method::Post, [&](const QHttpServerRequest& request) {
      return handleRequest(request);
    });
  httpServer->route(
    "/mcp", QHttpServerRequest::Method::Get | QHttpServerRequest::Method::Delete, [] {
      return QHttpServerResponse{StatusCode::MethodNotAllowed};
    });

  auto* tcpServer = new QTcpServer{httpServer};
  if (
    !tcpServer->listen(QHostAddress::LocalHost, quint16(port))
    || !httpServer->bind(tcpServer))
  {
    const auto error = tcpServer->errorString();
    qWarning() << "MCP server could not listen on port" << port << ":" << error;
    delete httpServer;
    setStatus(tr("Could not listen on port %1: %2").arg(port).arg(error));
    return;
  }

  m_httpServer = httpServer;
  m_port = port;
  setStatus(tr("Listening on http://127.0.0.1:%1/mcp").arg(port));
}

const QString& McpServer::status() const
{
  return m_status;
}

void McpServer::setStatus(QString status)
{
  if (status != m_status)
  {
    m_status = std::move(status);
    emit statusChanged();
  }
}

QHttpServerResponse McpServer::handleRequest(const QHttpServerRequest& request)
{
  if (!isAllowedOrigin(request.value("Origin")))
  {
    return StatusCode::Forbidden;
  }

  auto parseError = QJsonParseError{};
  const auto document = QJsonDocument::fromJson(request.body(), &parseError);
  if (parseError.error != QJsonParseError::NoError || !document.isObject())
  {
    return rpcError(QJsonValue{}, -32700, "Parse error", StatusCode::BadRequest);
  }

  const auto message = document.object();
  if (!message.contains("id") || !message.contains("method"))
  {
    // notifications and responses need no reply
    return StatusCode::Accepted;
  }

  const auto id = message["id"];
  const auto method = message["method"].toString();
  const auto params = message["params"].toObject();

  if (method == "initialize")
  {
    const auto requested = params["protocolVersion"].toString();
    const auto supported = std::ranges::any_of(
      SupportedProtocolVersions,
      [&](const auto* version) { return requested == version; });
    return rpcResult(
      id,
      {
        {"protocolVersion",
         supported ? requested : QString{SupportedProtocolVersions.front()}},
        {"capabilities", QJsonObject{{"tools", QJsonObject{}}}},
        {"serverInfo",
         QJsonObject{{"name", "TrenchBroom"}, {"version", getBuildVersion()}}},
        {"instructions", Instructions},
      });
  }
  if (method == "ping")
  {
    return rpcResult(id, {});
  }
  if (method == "tools/list")
  {
    return rpcResult(id, {{"tools", toolList()}});
  }
  if (method == "tools/call")
  {
    return rpcResult(id, callTool(m_appController, params));
  }
  return rpcError(id, -32601, "Method not found: " + method);
}

} // namespace tb::ui

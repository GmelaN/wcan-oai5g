/*
 * Licensed to the OpenAirInterface (OAI) Software Alliance under one or more
 * contributor license agreements.  See the NOTICE file distributed with
 * this work for additional information regarding copyright ownership.
 * The OpenAirInterface Software Alliance licenses this file to You under
 * the OAI Public License, Version 1.1  (the "License"); you may not use this file
 * except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.openairinterface.org/?page_id=698
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *-------------------------------------------------------------------------------
 * For more information about the OpenAirInterface (OAI) Software Alliance:
 *      contact@openairinterface.org
 */

#include <stdbool.h>
#include <stdint.h>
#include "rrc_cell_management.h"
#include "common/utils/assertions.h" // for DevAssert
#include "common/utils/collection/tree.h" // for RB_FOREACH
#include "common/utils/alg/find.h" // for find_if
#include "common/utils/ds/seq_arr.h" // for seq_arr_t
#include "common/utils/LOG/log.h" // for LOG_I, LOG_W, LOG_E
#include "openair2/F1AP/f1ap_ids.h" // for f1_ue_data_t, cu_get_f1_ue_data, cu_exists_f1_ue_data
#include "asn_application.h" // for ASN_STRUCT_FREE
#include "NR_MIB.h" // for asn_DEF_NR_MIB
#include "NR_SIB1.h" // for asn_DEF_NR_SIB1
#include "NR_MeasurementTimingConfiguration.h" // for asn_DEF_NR_MeasurementTimingConfiguration

/** @brief Comparison function for DU tree
 * @param[in] a Pointer to first DU container
 * @param[in] b Pointer to second DU container
 * @return Comparison result */
int du_compare(const nr_rrc_du_container_t *a, const nr_rrc_du_container_t *b)
{
  if (a->assoc_id > b->assoc_id)
    return 1;
  if (a->assoc_id == b->assoc_id)
    return 0;
  return -1; /* a->assoc_id < b->assoc_id */
}

// Generate RB tree functions for DU tree
RB_GENERATE(rrc_du_tree, nr_rrc_du_container_t, entries, du_compare);

/** @brief Find DU by SCTP association ID (uses DU RB-tree lookup)
 * @param[in] rrc Pointer to RRC instance
 * @param[in] assoc_id SCTP association ID
 * @return Pointer to the DU container, or NULL if not found
 * @note O(log N_DU) complexity using DU RB-tree lookup */
nr_rrc_du_container_t *get_du_by_assoc_id(gNB_RRC_INST *rrc, const sctp_assoc_t assoc_id)
{
  DevAssert(rrc != NULL);
  nr_rrc_du_container_t e = {.assoc_id = assoc_id};
  return RB_FIND(rrc_du_tree, &rrc->dus, &e);
}

/** @brief Comparison function for cell tree
 * @param[in] a Pointer to first cell container
 * @param[in] b Pointer to second cell container
 * @return Comparison result */
int rrc_cell_cmp(const struct nr_rrc_cell_container_t *a, const struct nr_rrc_cell_container_t *b)
{
  if (a->info.cell_id < b->info.cell_id)
    return -1;
  if (a->info.cell_id > b->info.cell_id)
    return 1;
  return 0;
}

/** @brief Generate RB tree functions for cell tree */
RB_GENERATE(rrc_cell_tree, nr_rrc_cell_container_t, entries, rrc_cell_cmp);

/** @brief Find cell container by cell ID (iterates global cell tree)
 * @param[in] cells Pointer to global cell tree
 * @param[in] cell_id Cell ID
 * @return Pointer to the cell container, or NULL if not found
 * @note O(log N_CELL) complexity using global cell tree */
nr_rrc_cell_container_t *get_cell_by_cell_id(struct rrc_cell_tree *cells, const uint64_t cell_id)
{
  DevAssert(cells != NULL);
  nr_rrc_cell_container_t search_key = {.info = {.cell_id = cell_id}};
  return RB_FIND(rrc_cell_tree, cells, &search_key);
}

/** @brief Find cell container by PCI (iterates global cell tree)
 * @param[in] cells Pointer to global cell tree
 * @param[in] pci Physical Cell ID to search for
 * @return Pointer to the cell container, or NULL if not found
 * @note O(N_CELL) complexity - linear scan of global tree */
nr_rrc_cell_container_t *get_cell_by_pci(struct rrc_cell_tree *cells, const uint16_t pci)
{
  DevAssert(cells != NULL);
  nr_rrc_cell_container_t *cell = NULL;
  RB_FOREACH (cell, rrc_cell_tree, cells) {
    if (cell->info.pci == pci)
      return cell;
  }
  return NULL;
}

/** @brief Find duplicate cell by cell ID or PCI across all cells using global tree
 * @param[in] cells Pointer to global cell tree
 * @param[in] cell_id Cell ID to check
 * @param[in] pci PCI to check
 * @return Pointer to existing cell with duplicate cell_id or PCI, or NULL if unique.
 *         Prioritizes cell_id over PCI (returns first duplicate found) */
nr_rrc_cell_container_t *rrc_find_duplicate_cell(struct rrc_cell_tree *cells, uint64_t cell_id, uint16_t pci)
{
  DevAssert(cells != NULL);

  // Check for duplicate cell_id first
  nr_rrc_cell_container_t *existing = get_cell_by_cell_id(cells, cell_id);
  if (existing != NULL)
    return existing;

  // Check for duplicate PCI
  existing = get_cell_by_pci(cells, pci);
  if (existing != NULL)
    return existing;

  return NULL;
}

static bool eq_cell_id(const void *vval, const void *vit)
{
  const uint64_t *id = (const uint64_t *)vval;
  const nr_rrc_cell_container_t **elem_ptr = (const nr_rrc_cell_container_t **)vit;
  return (*elem_ptr) != NULL && (*elem_ptr)->info.cell_id == *id;
}

/** @brief Retrieves cell for the input cell_id
 *  @param[in] cells Pointer to cells sequence array
 *  @param[in] cell_id Cell ID to search for
 *  @return Pointer to the found cell container, NULL if not found */
nr_rrc_cell_container_t *rrc_get_cell_for_du(seq_arr_t *cells, uint64_t cell_id)
{
  DevAssert(cells);
  elm_arr_t elm = find_if(cells, &cell_id, eq_cell_id);
  if (elm.found) {
    // elm.it points to an element in seq_arr, which stores nr_rrc_cell_container_t*
    nr_rrc_cell_container_t **cell_ptr = (nr_rrc_cell_container_t **)elm.it;
    return *cell_ptr;
  }
  return NULL;
}

/** @brief Adds a new cell to the DU's cells array
 *  @param[in] cells Pointer to DU's cells sequence array
 *  @param[in] cell Pointer to cell container to add
 *  @return Pointer to the newly added cell container, NULL on error
 *  @note Checks for duplicate cell_id before adding */
nr_rrc_cell_container_t *rrc_add_cell_to_du(seq_arr_t *cells, nr_rrc_cell_container_t *cell)
{
  DevAssert(cells);
  DevAssert(cell);

  nr_rrc_cell_container_t *exists = rrc_get_cell_for_du(cells, cell->info.cell_id);
  if (exists) {
    LOG_E(NR_RRC, "Trying to add an already existing cell with ID=%lu\n", cell->info.cell_id);
    return NULL;
  }

  seq_arr_push_back(cells, &cell, sizeof(nr_rrc_cell_container_t *));
  LOG_I(NR_RRC, "Added cell %lu to DU cells array (total cells = %ld)\n", cell->info.cell_id, seq_arr_size(cells));

  return cell;
}

/** @brief Removes a cell from the DU's cells array
 *  @param[in] cells Pointer to DU's cells sequence array
 *  @param[in] cell Pointer to the cell container to remove */
void rrc_rm_cell_from_du(seq_arr_t *cells, nr_rrc_cell_container_t *cell)
{
  DevAssert(cells);
  DevAssert(cell);
  // Find the cell pointer in the seq_arr (array of nr_rrc_cell_container_t*)
  void *cell_ptr = NULL;
  FOR_EACH_SEQ_ARR(nr_rrc_cell_container_t **, it, cells) {
    if (*it == cell) {
      cell_ptr = it;
      break;
    }
  }
  if (cell_ptr != NULL) {
    LOG_I(NR_RRC, "Removing cell %lu from DU cells array\n", cell->info.cell_id);
    seq_arr_erase(cells, cell_ptr);
  }
}

/** @brief Get serving cell from UE's serving_cells array by serving_cell_id
 * @param[in] ue UE context
 * @param[in] serving_cell_id ServCellIndex (0 = PCell, 1-31 = SCell)
 * @return Pointer to serving cell entry, or NULL if not found */
ue_serving_cell_t *rrc_get_ue_serving_cell_by_id(const gNB_RRC_UE_t *ue, uint8_t serving_cell_id)
{
  DevAssert(ue);

  FOR_EACH_SEQ_ARR(ue_serving_cell_t *, scell, &ue->serving_cells) {
    if (scell->serving_cell_id == serving_cell_id)
      return scell;
  }
  return NULL;
}


/** @brief Add a new serving cell to UE's serving_cells array
 * @param[in] rrc RRC instance (needed to lookup cell and get assoc_id)
 * @param[in] ue UE context
 * @param[in] nci NR Cell Identity (cell_id)
 * @param[in] serving_cell_id ServCellIndex (0 = PCell, 1-31 = SCell)
 * @return Pointer to the added serving cell entry, or NULL on error
 * @note Assumes serving_cells array is already initialized.
 *       If serving_cell_id already exists with same nci, returns existing (no-op).
 *       If serving_cell_id exists with different nci, returns NULL (rejects update).
 *       Enforces maximum of RRC_MAX_NUM_SERVING_CELLS items.
 *       Caches PCell pointer for O(1) access. */
ue_serving_cell_t *rrc_add_ue_serving_cell(gNB_RRC_UE_t *ue, const nr_rrc_cell_container_t *cell, uint8_t serving_cell_id)
{
  DevAssert(ue);
  DevAssert(serving_cell_id >= 0 && serving_cell_id < RRC_MAX_NUM_SERVING_CELLS);

  // Check maximum number of items in list
  size_t current_count = seq_arr_size(&ue->serving_cells);
  if (current_count >= RRC_MAX_NUM_SERVING_CELLS) {
    LOG_E(NR_RRC, "Maximum number of serving cells (%d) reached\n", RRC_MAX_NUM_SERVING_CELLS);
    return NULL;
  }

  // Check if serving cell with this serving_cell_id already exists
  ue_serving_cell_t *existing = rrc_get_ue_serving_cell_by_id(ue, serving_cell_id);
  if (existing != NULL) {
    // If it's the same nci, return existing
    if (existing->nci == cell->info.cell_id) {
      LOG_D(NR_RRC, "Serving cell %d already has cell %ld\n", serving_cell_id, cell->info.cell_id);
      return existing;
    }
    // Reject if already exists with different nci
    LOG_E(NR_RRC, "Serving cell with serving_cell_id %d already exists with different nci\n", serving_cell_id);
    return NULL;
  }

  // Add new serving cell entry
  LOG_I(NR_RRC,
        "Adding new %s (cell %ld, assoc_id %d)\n",
        serving_cell_id == RRC_PCELL_INDEX ? "PCell" : "SCell",
        cell->info.cell_id,
        cell->assoc_id);
  ue_serving_cell_t new_cell = {.nci = cell->info.cell_id, .serving_cell_id = serving_cell_id, .assoc_id = cell->assoc_id};
  seq_arr_push_back(&ue->serving_cells, &new_cell, sizeof(ue_serving_cell_t));

  // Cache PCell pointer for O(1) access
  if (serving_cell_id == RRC_PCELL_INDEX) {
    ue->pcell = (nr_rrc_cell_container_t *)cell;
    DevAssert(ue->pcell != NULL);
  }

  return rrc_get_ue_serving_cell_by_id(ue, serving_cell_id);
}

/** @brief Remove serving cells that belong to a specific DU
 * @param[in] ue UE context
 * @param[in] assoc_id Association ID of the DU
 * @note Removes all serving cells (including PCell) that belong to the specified DU.
 *       Clears cached PCell pointer if PCell is removed.
 *       Uses stored assoc_id for O(k) comparison without cell lookup. */
void rrc_remove_ue_scells_from_du(gNB_RRC_UE_t *ue, sctp_assoc_t assoc_id)
{
  DevAssert(ue);
  LOG_I(NR_RRC, "Removing SCells from DU (assoc_id=%d) for UE %d\n", assoc_id, ue->rrc_ue_id);

  // Collect indices of SCells to delete (don't modify array while iterating)
  uint32_t indices_to_delete[RRC_MAX_NUM_SERVING_CELLS];
  size_t num_to_delete = 0;
  uint32_t index = 0;
  bool pcell_removed = false;

  FOR_EACH_SEQ_ARR (ue_serving_cell_t *, scell, &ue->serving_cells) {
    // Use stored assoc_id for direct comparison
    if (scell->assoc_id == assoc_id) {
      indices_to_delete[num_to_delete++] = index;
      // Check if PCell is being removed
      if (scell->serving_cell_id == RRC_PCELL_INDEX) {
        pcell_removed = true;
      }
    }
    index++;
  }

  // Now delete the collected serving cells from end to beginning for safety
  for (size_t i = num_to_delete; i > 0; i--) {
    uint32_t idx = indices_to_delete[i - 1];
    void *it = seq_arr_at(&ue->serving_cells, idx);
    seq_arr_erase(&ue->serving_cells, it);
  }

  // Clear cached PCell pointer if PCell was removed
  if (pcell_removed) {
    ue->pcell = NULL;
  }
}

/** @brief Get cell container for UE based on UE's PCell
 * @param[in] ue UE context
 * @return Pointer to cell container, or NULL if not found
 * @note O(1) direct access via cached PCell pointer */
nr_rrc_cell_container_t *rrc_get_pcell_for_ue(const gNB_RRC_UE_t *ue)
{
  DevAssert(ue);
  return ue->pcell;
}

/** @brief Validate that UE's cell association is valid
 * @param[in] ue UE context
 * @return true if cell exists and matches DU association, false otherwise
 * @note Checks that UE has a PCell in serving_cells array and assoc_id matches F1 UE data */
bool validate_ue_cell_association(const gNB_RRC_UE_t *ue)
{
  if (ue == NULL)
    return false;

  // Fetch pCell
  nr_rrc_cell_container_t *cell = rrc_get_pcell_for_ue(ue);
  if (cell == NULL)
    return false;

  // Check consistency with F1 UE data
  if (!cu_exists_f1_ue_data(ue->rrc_ue_id))
    return false;

  f1_ue_data_t ue_data = cu_get_f1_ue_data(ue->rrc_ue_id);
  return (cell->assoc_id == ue_data.du_assoc_id);
}

/** @brief Free a cell container and all its associated resources
 * @param[in] cell Pointer to the cell container to free
 * @note Frees ASN.1 structures (mib, sib1, mtc) and the cell container itself
 * @note Does NOT remove the cell from the tree - caller must do RB_REMOVE first */
void rrc_free_cell_container(nr_rrc_cell_container_t *cell)
{
  DevAssert(cell);
  ASN_STRUCT_FREE(asn_DEF_NR_MIB, cell->mib);
  ASN_STRUCT_FREE(asn_DEF_NR_SIB1, cell->sib1);
  ASN_STRUCT_FREE(asn_DEF_NR_MeasurementTimingConfiguration, cell->mtc);
  free(cell);
}

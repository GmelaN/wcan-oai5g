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

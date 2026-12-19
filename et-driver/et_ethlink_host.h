/* SPDX-License-Identifier: GPL-2.0 */
#ifndef __ET_ETHLINK_HOST_H
#define __ET_ETHLINK_HOST_H

struct et_pci_dev;

int et_ethlink_init(struct et_pci_dev *et_dev);		/* probe: netdev */
void et_ethlink_exit(struct et_pci_dev *et_dev);	/* remove */
void et_ethlink_attach(struct et_pci_dev *et_dev);	/* ET device up */
void et_ethlink_detach(struct et_pci_dev *et_dev);	/* ET device down */

#endif
